#include "paradise_api.h"
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <iostream>
#include <random>
#include <chrono>
#include <sstream>
#include <iomanip>
#include <signal.h>

using namespace std;


#ifndef __NR_reboot
#if defined(__aarch64__) || defined(__arm__)
#define __NR_reboot 142
#elif defined(__x86_64__)
#define __NR_reboot 169
#elif defined(__i386__)
#define __NR_reboot 88
#elif defined(SYS_reboot)
#define __NR_reboot SYS_reboot
#else
#error "__NR_reboot not defined and cannot be determined for this architecture"
#endif
#endif

// 以下这些属于对接逻辑（也就是你不想暴露的底层结构），它们被完全隐藏在这个 cpp 中
#define PARADISE_INSTALL_MAGIC1 0x7A3B9C4D
#define PARADISE_INSTALL_MAGIC2 0x2F8E1D6B

struct paradise_memory_rw_cmd {
    pid_t pid;
    uintptr_t src_va;
    uintptr_t dst_va;
    size_t size;
    uintptr_t phy_addr;
};

struct paradise_batch_read_cmd {
    pid_t pid;
    uint32_t count;
    uintptr_t items;
    uintptr_t buffer;
    uint32_t buffer_size;
    uint32_t reserved;
};

static_assert(sizeof(paradise_batch_read_item) == 16,
              "paradise_batch_read_item ABI mismatch");
static_assert(offsetof(paradise_batch_read_item, addr) == 0 &&
              offsetof(paradise_batch_read_item, size) == 8,
              "paradise_batch_read_item field layout mismatch");
static_assert(sizeof(paradise_batch_read_cmd) == 32,
              "paradise_batch_read_cmd ABI mismatch");
static_assert(offsetof(paradise_batch_read_cmd, pid) == 0 &&
              offsetof(paradise_batch_read_cmd, count) == 4 &&
              offsetof(paradise_batch_read_cmd, items) == 8 &&
              offsetof(paradise_batch_read_cmd, buffer) == 16 &&
              offsetof(paradise_batch_read_cmd, buffer_size) == 24 &&
              offsetof(paradise_batch_read_cmd, reserved) == 28,
              "paradise_batch_read_cmd field layout mismatch");

struct paradise_get_module_base_cmd {
    pid_t pid;
    char name[256];
    uintptr_t base;
    uintptr_t end;
    int vm_flag;
};

struct paradise_find_proc_cmd {
    pid_t pid;
    char name[256];
};

struct paradise_is_proc_alive_cmd {
    pid_t pid;
    int alive;
};

struct paradise_list_processes_cmd {
    uint8_t *bitmap;
    size_t bitmap_size;
    size_t process_count;
};

struct paradise_touch_event_cmd {
    uint64_t type;
    uint32_t x;
    uint32_t y;
    uint32_t slot_mask;
};

struct paradise_touch_init_cmd {
    int max_x;
    int max_y;
};

static_assert(sizeof(paradise_touch_init_cmd) == 8,
              "paradise_touch_init_cmd ABI mismatch");

static_assert(sizeof(paradise_touch_event_cmd) == 24,
              "paradise_touch_event_cmd ABI mismatch");
static_assert(offsetof(paradise_touch_event_cmd, type) == 0 &&
              offsetof(paradise_touch_event_cmd, x) == 8 &&
              offsetof(paradise_touch_event_cmd, y) == 12 &&
              offsetof(paradise_touch_event_cmd, slot_mask) == 16,
              "paradise_touch_event_cmd field layout mismatch");

struct paradise_main_thread_elf0_cmd {
    pid_t pid;
    uintptr_t elf0;
};

struct paradise_thread_tpidr_el0_cmd {
    pid_t tid;
    uintptr_t tpidr_el0;
};

struct paradise_thread_pac_key_cmd {
    pid_t tid;
    uint64_t lo;
    uint64_t hi;
    uint32_t algo;
};

struct paradise_bind_thread_pacga_key_cmd {
    pid_t tid;
    pid_t target_tid;
};

#define PARADISE_IOCTL_READ_MEMORY _IOWR('W', 9, struct paradise_memory_rw_cmd)
#define PARADISE_IOCTL_GET_MODULE_BASE _IOWR('W', 10, struct paradise_get_module_base_cmd)
#define PARADISE_IOCTL_FIND_PROCESS _IOWR('W', 11, struct paradise_find_proc_cmd)
#define PARADISE_IOCTL_WRITE_MEMORY _IOWR('W', 12, struct paradise_memory_rw_cmd)
#define PARADISE_IOCTL_IS_PROCESS_ALIVE _IOWR('W', 13, struct paradise_is_proc_alive_cmd)
#define PARADISE_IOCTL_BATCH_READ_MEMORY _IOWR('W', 14, struct paradise_batch_read_cmd)
#define PARADISE_IOCTL_LIST_PROCESSES _IOWR('W', 19, struct paradise_list_processes_cmd)
/* INIT returns native ranges; EVENT uses the input_compat slot mask. */
#define PARADISE_IOCTL_TOUCH_INIT    _IOR('W', 30, struct paradise_touch_init_cmd)
#define PARADISE_IOCTL_TOUCH_EVENT   _IOW('W', 31, struct paradise_touch_event_cmd)
#define PARADISE_TOUCH_DOWN          2ULL
#define PARADISE_TOUCH_MOVE          3ULL
#define PARADISE_TOUCH_UP            4ULL
#define PARADISE_IOCTL_GET_MAIN_THREAD_ELF0  _IOWR('W', 56, struct paradise_main_thread_elf0_cmd)
#define PARADISE_IOCTL_GET_THREAD_TPIDR_EL0  _IOWR('W', 57, struct paradise_thread_tpidr_el0_cmd)
#define PARADISE_IOCTL_GET_THREAD_PACGA_KEY  _IOWR('W', 58, struct paradise_thread_pac_key_cmd)
#define PARADISE_IOCTL_GET_THREAD_PACIA_KEY  _IOWR('W', 59, struct paradise_thread_pac_key_cmd)
#define PARADISE_IOCTL_BIND_THREAD_PACGA_KEY _IOWR('W', 60, struct paradise_bind_thread_pacga_key_cmd)


/* ===== IPI 远程线程现场操作（与内核侧 paradise_ipi.h 保持一致） ===== */
#define IPI_WRITE_REG (1u << 0)
#define IPI_WRITE_PC  (1u << 1)

struct ipi_regs_snapshot {
    uint64_t regs[31];
    uint64_t sp;
    uint64_t pc;
    uint64_t pstate;
    uint32_t valid;
    uint32_t is_user;
};

struct ipi_read_req {
    uint32_t tid;
    uint32_t pad;
    struct ipi_regs_snapshot snap;
};

struct ipi_fp_snapshot {
    struct ipi_regs_snapshot gp;
    uint8_t q_pad[8];
    uint8_t q[32][16];
    uint32_t fpsr;
    uint32_t fpcr;
    uint64_t timestamp_ns;
    uint32_t valid;
    uint32_t fp_source;
};

struct ipi_fp_read_req {
    uint32_t tid;
    uint32_t pad;
    struct ipi_fp_snapshot snap;
};

struct ipi_fp_write_req {
    uint32_t tid;
    uint32_t reg_idx;
    uint64_t value[2];
    uint32_t applied;
    uint32_t pad;
};

struct ipi_write_req {
    uint32_t tid;
    uint32_t flags;
    uint32_t reg_idx;
    uint32_t pad;
    uint64_t reg_value;
    uint64_t pc_value;
    uint32_t applied;
    uint32_t pad2;
};

struct ipi_sampler_cfg {
    uint32_t tid;
    uint32_t interval_us;
    uint32_t jitter_pct;
    uint32_t max_samples;
};

struct ipi_sample_fetch_cmd {
    uint64_t buf;
    uint32_t max_samples;
    uint32_t fetched;
    uint32_t dropped;
    uint32_t pad;
};

static_assert(sizeof(struct ipi_regs_snapshot) == sizeof(paradise_ipi_regs),
              "ipi snapshot ABI mismatch");
static_assert(sizeof(struct ipi_regs_snapshot) == 280,
              "ipi_regs_snapshot ABI mismatch");
static_assert(sizeof(struct ipi_fp_snapshot) == 824,
              "ipi_fp_snapshot ABI mismatch");
static_assert(offsetof(struct ipi_fp_snapshot, q) == 288,
              "ipi_fp_snapshot q offset mismatch");
static_assert(sizeof(struct ipi_fp_write_req) == 32,
              "ipi_fp_write_req ABI mismatch");
static_assert(offsetof(struct ipi_fp_write_req, value) == 8 &&
              offsetof(struct ipi_fp_write_req, applied) == 24,
              "ipi_fp_write_req field layout mismatch");

#define IPI_IOC_READ_ONCE    _IOWR('I', 0x1, struct ipi_read_req)
#define IPI_IOC_FP_READ_ONCE _IOWR('I', 0x6, struct ipi_fp_read_req)
#define IPI_IOC_FP_WRITE_ONCE _IOWR('I', 0x8, struct ipi_fp_write_req)
#define IPI_IOC_WRITE_ONCE   _IOWR('I', 0x2, struct ipi_write_req)
#define IPI_IOC_SAMPLE_START _IOW('I', 0x3, struct ipi_sampler_cfg)
#define IPI_IOC_SAMPLE_STOP  _IO('I', 0x4)
#define IPI_IOC_SAMPLE_FETCH _IOWR('I', 0x5, struct ipi_sample_fetch_cmd)
#define IPI_IOC_SAMPLE_STATS _IOR('I', 0x7, paradise_ipi_sampler_stats)


struct paradise_bp_records_cmd {
    uint32_t point_index;
    uint32_t start_index;
    uint32_t capacity;
    uint32_t count;
    paradise_bp_record *records;
};

struct paradise_bp_record_cmd {
    uint32_t point_index;
    uint32_t record_index;
    paradise_bp_record record;
};

struct paradise_bp_clear_records_cmd {
    int32_t point_index;
};

struct paradise_ptebp_coord_samples_cmd {
    uint64_t after_sequence;
    uint64_t newest_sequence;
    uint32_t capacity;
    uint32_t count;
    paradise_ptebp_coord_sample *samples;
};

/* Starts a new session for the target's socket UID. A zero min/max selects
 * 16/2048 bytes. max_payload truncates larger datagrams, not filters them.
 */
struct paradise_udp_init_req {
    int32_t pid;
    uint32_t reserved0;
    uint16_t min_payload;
    uint16_t max_payload;
    uint32_t reserved1;
};

#define PARADISE_IOCTL_HWBP_SET \
    _IOWR('W', 40, struct paradise_bp_config)
#define PARADISE_IOCTL_HWBP_REMOVE \
    _IOWR('W', 41, int)
#define PARADISE_IOCTL_HWBP_GET_CONFIG \
    _IOWR('W', 42, struct paradise_bp_config)
#define PARADISE_IOCTL_HWBP_GET_RECORDS \
    _IOWR('W', 43, struct paradise_bp_records_cmd)
#define PARADISE_IOCTL_HWBP_SET_RECORD \
    _IOWR('W', 44, struct paradise_bp_record_cmd)
#define PARADISE_IOCTL_HWBP_CLEAR_RECORDS \
    _IOWR('W', 45, struct paradise_bp_clear_records_cmd)

#define PARADISE_IOCTL_PTEBP_SET \
    _IOWR('W', 70, struct paradise_bp_config)
#define PARADISE_IOCTL_PTEBP_REMOVE \
    _IOWR('W', 71, int)
#define PARADISE_IOCTL_PTEBP_GET_CONFIG \
    _IOWR('W', 72, struct paradise_bp_config)
#define PARADISE_IOCTL_PTEBP_GET_RECORDS \
    _IOWR('W', 73, struct paradise_bp_records_cmd)
#define PARADISE_IOCTL_PTEBP_SET_RECORD \
    _IOWR('W', 74, struct paradise_bp_record_cmd)
#define PARADISE_IOCTL_PTEBP_CLEAR_RECORDS \
    _IOWR('W', 75, struct paradise_bp_clear_records_cmd)
#define PARADISE_IOCTL_PTEBP_GET_COORD_SAMPLES \
    _IOWR('W', 76, struct paradise_ptebp_coord_samples_cmd)

#define PARADISE_IOCTL_CLONEBP_SET \
    _IOWR('W', 80, struct paradise_bp_config)
#define PARADISE_IOCTL_CLONEBP_REMOVE \
    _IOWR('W', 81, int)
#define PARADISE_IOCTL_CLONEBP_GET_CONFIG \
    _IOWR('W', 82, struct paradise_bp_config)
#define PARADISE_IOCTL_CLONEBP_GET_RECORDS \
    _IOWR('W', 83, struct paradise_bp_records_cmd)
#define PARADISE_IOCTL_CLONEBP_SET_RECORD \
    _IOWR('W', 84, struct paradise_bp_record_cmd)
#define PARADISE_IOCTL_CLONEBP_CLEAR_RECORDS \
    _IOWR('W', 85, struct paradise_bp_clear_records_cmd)

#define PARADISE_IOCTL_UDP_INIT \
    _IOW('W', 90, struct paradise_udp_init_req)
#define PARADISE_IOCTL_UDP_STOP _IO('W', 92)
#define PARADISE_IOCTL_UDP_BIND_FD \
    _IOWR('W', 93, struct paradise_udp_bind_req)
#define PARADISE_IOCTL_UDP_READ \
    _IOWR('W', 94, struct paradise_udp_read_req)

static_assert(sizeof(paradise_udp_init_req) == 16,
              "paradise_udp_init_req ABI mismatch");

static_assert(sizeof(paradise_bp_records_cmd) == 24,
              "paradise_bp_records_cmd ABI mismatch");
static_assert(offsetof(paradise_bp_records_cmd, records) == 16,
              "paradise_bp_records_cmd field layout mismatch");
static_assert(sizeof(paradise_bp_record_cmd) == 864,
              "paradise_bp_record_cmd ABI mismatch");
static_assert(offsetof(paradise_bp_record_cmd, record) == 16,
              "paradise_bp_record_cmd field layout mismatch");
static_assert(sizeof(paradise_bp_clear_records_cmd) == 4,
              "paradise_bp_clear_records_cmd ABI mismatch");
static_assert(sizeof(paradise_ptebp_coord_samples_cmd) == 32,
              "paradise_ptebp_coord_samples_cmd ABI mismatch");
struct paradise_msm_open_req {
    uint32_t width, height, refresh_hz, reserved;
};

struct paradise_msm_pixel_frame {
    uint32_t abi, format, width, height, stride, flags;
    uint64_t pixels, bytes, sequence, reserved[2];
};
struct paradise_msm_refresh_config {
    uint32_t abi, refresh_hz, reserved[2];
};
static_assert(sizeof(paradise_msm_pixel_frame) == 64, "pixel frame ABI mismatch");
static_assert(offsetof(paradise_msm_pixel_frame, pixels) == 24, "pixel pointer offset mismatch");
static_assert(sizeof(paradise_msm_refresh_config) == 16, "refresh config ABI mismatch");

struct paradise_msm_packet {
    uint32_t magic, version, bytes, commands;
    uint32_t flags, reserved[3];
};

struct paradise_msm_command {
    uint32_t op, argb;
    int32_t x, y, x2, y2;
    uint32_t thickness, scale;
    uint32_t text_offset, text_bytes, reserved[2];
};

#define PARADISE_MSM_ABI 1U
#define PARADISE_MSM_MAGIC 0x3157444bU
#define PARADISE_MSM_CLEAR 1U
#define PARADISE_MSM_LINE 1U
#define PARADISE_MSM_RECT 2U
#define PARADISE_MSM_FILL 3U
#define PARADISE_MSM_TEXT 4U
#define PARADISE_IOCTL_MSM_OPEN _IOW('W', 100, struct paradise_msm_open_req)
#define PARADISE_IOCTL_MSM_INFO _IOR('K', 1, struct paradise_msm_status)
#define PARADISE_IOCTL_MSM_HIDE _IO('K', 2)
#define PARADISE_IOCTL_MSM_GLYPH _IOW('K', 3, struct paradise_msm_glyph)
#define PARADISE_IOCTL_MSM_REFRESH_INFO _IOR('K', 4, struct paradise_msm_refresh_status)
#define PARADISE_IOCTL_MSM_CAPS _IOR('W', 101, struct paradise_msm_caps)
#define PARADISE_IOCTL_MSM_PIXEL_FRAME _IOWR('K', 5, struct paradise_msm_pixel_frame)
#define PARADISE_IOCTL_MSM_SET_REFRESH _IOW('K', 6, struct paradise_msm_refresh_config)

static_assert(sizeof(paradise_msm_open_req) == 16, "paradise_msm_open_req ABI mismatch");
static_assert(sizeof(paradise_msm_packet) == 32, "paradise_msm_packet ABI mismatch");
static_assert(sizeof(paradise_msm_command) == 48, "paradise_msm_command ABI mismatch");

struct paradise_msm_frame {
    int fd;
    uint32_t width, height;
    uint32_t count, text_bytes, flags;
    bool recording;
    int error;
    paradise_msm_command commands[PARADISE_MSM_MAX_COMMANDS];
    unsigned char text[65536];
};

static bool msm_fail(int error)
{
    errno = error;
    return false;
}

static void msm_reset_frame(paradise_msm_frame *frame)
{
    frame->count = 0;
    frame->text_bytes = 0;
    frame->flags = PARADISE_MSM_CLEAR;
    frame->recording = false;
    frame->error = 0;
}

static bool msm_check_frame(const paradise_msm_frame *frame)
{
    if (!frame)
        return msm_fail(EBADF);
    if (!frame->recording)
        return msm_fail(EPROTO);
    return frame->error ? msm_fail(frame->error) : true;
}

static bool msm_invalidate_frame(paradise_msm_frame *frame, int error)
{
    if (frame && frame->recording && !frame->error)
        frame->error = error;
    return msm_fail(error);
}

static bool msm_coordinate_valid(int value)
{
    return value >= -16384 && value <= 16384;
}

static paradise_msm_command *msm_append_command(paradise_msm_frame *frame,
                                               uint32_t op, int x, int y, uint32_t argb)
{
    if (frame->count == PARADISE_MSM_MAX_COMMANDS) {
        msm_invalidate_frame(frame, ENOSPC);
        return nullptr;
    }
    paradise_msm_command *command = &frame->commands[frame->count++];
    *command = {};
    command->op = op;
    command->x = x;
    command->y = y;
    command->argb = argb;
    return command;
}

static bool msm_rectangle(paradise_msm_frame *frame, uint32_t op, int x, int y,
                          int width, int height, uint32_t thickness, uint32_t argb)
{
    if (!msm_check_frame(frame))
        return false;
    if (!msm_coordinate_valid(x) || !msm_coordinate_valid(y) ||
        width < 1 || width > 16384 || height < 1 || height > 16384 ||
        (op == PARADISE_MSM_RECT && (!thickness || thickness > 32)))
        return msm_invalidate_frame(frame, EINVAL);
    auto *command = msm_append_command(frame, op, x, y, argb);
    if (!command)
        return false;
    command->x2 = width;
    command->y2 = height;
    command->thickness = thickness;
    return true;
}

int paradise_driver::install_driver_fd()
{
    int out_fd = -1;
    long ret = syscall(__NR_reboot, PARADISE_INSTALL_MAGIC1, PARADISE_INSTALL_MAGIC2, 0, &out_fd);

    if (out_fd < 0) {
        printf("install_driver_fd: fd not installed, ret=%ld, errno=%d\n", ret, errno);
        return -1;
    }

    printf("install_driver_fd: fd=%d installed successfully\n", out_fd);
    return out_fd;
}

void paradise_driver::ensure_connected()
{
    fd = install_driver_fd();
    if (fd < 0) {
        printf("Paradise: 无法连接驱动（未刷入或不可用），相关 API 将失败\n");
    }
    printf("识别到Paradise Driver | fd %d\n", fd);
}

paradise_driver::paradise_driver() : pid(0), fd(-1)
{
    ensure_connected();
}

paradise_driver::~paradise_driver()
{
    msm_close();
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
}

void paradise_driver::initialize(pid_t target_pid) { this->pid = target_pid; }

pid_t paradise_driver::get_pid(const char *name)
{
    if (fd < 0)
        return 0;

    struct paradise_find_proc_cmd cmd = {};
    strncpy(cmd.name, name, sizeof(cmd.name) - 1);

    if (ioctl(fd, PARADISE_IOCTL_FIND_PROCESS, &cmd) != 0)
        return 0;

    return cmd.pid;
}

uintptr_t paradise_driver::get_module_base(const char *name)
{
    if (fd < 0 || this->pid <= 0)
        return 0;

    struct paradise_get_module_base_cmd cmd = {this->pid, "", 0, 0, 0};
    strncpy(cmd.name, name, sizeof(cmd.name) - 1);
    if (ioctl(fd, PARADISE_IOCTL_GET_MODULE_BASE, &cmd) != 0)
        return 0;
    return cmd.base;
}

bool paradise_driver::is_process_alive(pid_t check_pid, int *alive_out)
{
    if (!alive_out || fd < 0)
        return false;

    struct paradise_is_proc_alive_cmd cmd = {};
    cmd.pid = check_pid;
    if (ioctl(fd, PARADISE_IOCTL_IS_PROCESS_ALIVE, &cmd) != 0)
        return false;
    *alive_out = cmd.alive;
    return true;
}

bool paradise_driver::list_processes(uint8_t *bitmap, size_t bitmap_size, size_t *process_count_out)
{
    if (!bitmap || bitmap_size < 8192 || fd < 0)
        return false;

    struct paradise_list_processes_cmd cmd = {};
    cmd.bitmap = bitmap;
    cmd.bitmap_size = bitmap_size;
    if (ioctl(fd, PARADISE_IOCTL_LIST_PROCESSES, &cmd) != 0)
        return false;
    if (process_count_out)
        *process_count_out = cmd.process_count;
    return true;
}

uintptr_t paradise_driver::get_main_thread_elf0(pid_t target_pid)
{
    if (fd < 0 || target_pid <= 0)
        return 0;

    struct paradise_main_thread_elf0_cmd cmd = {};
    cmd.pid = target_pid;
    if (ioctl(fd, PARADISE_IOCTL_GET_MAIN_THREAD_ELF0, &cmd) != 0)
        return 0;
    return cmd.elf0;
}

uintptr_t paradise_driver::get_thread_tpidr_el0(pid_t tid)
{
    if (fd < 0 || tid <= 0)
        return 0;

    struct paradise_thread_tpidr_el0_cmd cmd = {};
    cmd.tid = tid;
    if (ioctl(fd, PARADISE_IOCTL_GET_THREAD_TPIDR_EL0, &cmd) != 0)
        return 0;
    return cmd.tpidr_el0;
}

bool paradise_driver::get_thread_pacga_key(pid_t tid, uint64_t *lo,
                                           uint64_t *hi, uint32_t *algo)
{
    if (fd < 0 || tid <= 0 || !lo || !hi)
        return false;

    struct paradise_thread_pac_key_cmd cmd = {};
    cmd.tid = tid;
    if (ioctl(fd, PARADISE_IOCTL_GET_THREAD_PACGA_KEY, &cmd) != 0)
        return false;

    *lo = cmd.lo;
    *hi = cmd.hi;
    if (algo)
        *algo = cmd.algo;
    return true;
}

bool paradise_driver::get_thread_pacia_key(pid_t tid, uint64_t *lo,
                                           uint64_t *hi, uint32_t *algo)
{
    if (fd < 0 || tid <= 0 || !lo || !hi)
        return false;

    struct paradise_thread_pac_key_cmd cmd = {};
    cmd.tid = tid;
    if (ioctl(fd, PARADISE_IOCTL_GET_THREAD_PACIA_KEY, &cmd) != 0)
        return false;

    *lo = cmd.lo;
    *hi = cmd.hi;
    if (algo)
        *algo = cmd.algo;
    return true;
}

bool paradise_driver::bind_thread_pacga_key(pid_t tid, pid_t target_tid)
{
    if (fd < 0 || tid <= 0 || target_tid <= 0)
        return false;

    struct paradise_bind_thread_pacga_key_cmd cmd = {};
    cmd.tid = tid;
    cmd.target_tid = target_tid;
    return ioctl(fd, PARADISE_IOCTL_BIND_THREAD_PACGA_KEY, &cmd) == 0;
}

bool paradise_driver::ipi_read_regs(pid_t tid, paradise_ipi_regs *out)
{
    if (fd < 0 || tid <= 0 || !out)
        return false;

    struct ipi_read_req req = {};
    req.tid = (uint32_t)tid;
    if (ioctl(fd, IPI_IOC_READ_ONCE, &req) != 0)
        return false;

    memcpy(out, &req.snap, sizeof(*out));
    return out->valid != 0;
}

bool paradise_driver::ipi_read_fp_regs(pid_t tid, paradise_ipi_fp_regs *out)
{
    if (fd < 0 || tid <= 0 || !out)
        return false;

    struct ipi_fp_read_req req = {};
    req.tid = (uint32_t)tid;
    if (ioctl(fd, IPI_IOC_FP_READ_ONCE, &req) != 0)
        return false;

    memcpy(out, &req.snap, sizeof(*out));
    return out->valid != 0 && out->gp.valid != 0;
}

bool paradise_driver::ipi_write_reg(pid_t tid, uint32_t reg_idx, uint64_t value)
{
    if (fd < 0 || tid <= 0 || reg_idx > 30)
        return false;

    struct ipi_write_req req = {};
    req.tid = (uint32_t)tid;
    req.flags = IPI_WRITE_REG;
    req.reg_idx = reg_idx;
    req.reg_value = value;
    if (ioctl(fd, IPI_IOC_WRITE_ONCE, &req) != 0)
        return false;
    return req.applied != 0;
}

bool paradise_driver::ipi_write_qreg(pid_t tid, uint32_t reg_idx, const uint8_t value[16])
{
    if (fd < 0) {
        errno = EBADF;
        return false;
    }
    if (tid <= 0 || reg_idx > 31 || !value) {
        errno = EINVAL;
        return false;
    }

    struct ipi_fp_write_req req = {};
    req.tid = (uint32_t)tid;
    req.reg_idx = reg_idx;
    memcpy(req.value, value, sizeof(req.value));
    if (ioctl(fd, IPI_IOC_FP_WRITE_ONCE, &req) != 0)
        return false;
    return req.applied != 0;
}

bool paradise_driver::ipi_write_pc(pid_t tid, uint64_t target_pc)
{
    if (fd < 0 || tid <= 0)
        return false;

    struct ipi_write_req req = {};
    req.tid = (uint32_t)tid;
    req.flags = IPI_WRITE_PC;
    req.pc_value = target_pc;
    if (ioctl(fd, IPI_IOC_WRITE_ONCE, &req) != 0)
        return false;
    return req.applied != 0;
}

bool paradise_driver::ipi_sample_start(pid_t tid, uint32_t interval_us,
                                       uint32_t jitter_pct, uint32_t max_samples)
{
    if (fd < 0 || tid <= 0)
        return false;

    struct ipi_sampler_cfg cfg = {};
    cfg.tid = (uint32_t)tid;
    cfg.interval_us = interval_us;
    cfg.jitter_pct = jitter_pct;
    cfg.max_samples = max_samples;
    return ioctl(fd, IPI_IOC_SAMPLE_START, &cfg) == 0;
}

bool paradise_driver::ipi_sample_stop()
{
    if (fd < 0)
        return false;
    return ioctl(fd, IPI_IOC_SAMPLE_STOP) == 0;
}

uint32_t paradise_driver::ipi_sample_fetch(paradise_ipi_regs *out,
                                           uint32_t capacity, uint32_t *dropped)
{
    uint32_t fetched = 0;
    ipi_sample_fetch_checked(out, capacity, &fetched, dropped);
    return fetched;
}

bool paradise_driver::ipi_sample_fetch_checked(paradise_ipi_regs *out,
                                               uint32_t capacity,
                                               uint32_t *fetched, uint32_t *dropped)
{
    if (fetched)
        *fetched = 0;
    if (dropped)
        *dropped = 0;
    if (fd < 0) {
        errno = EBADF;
        return false;
    }
    if (!out || !fetched || !capacity || capacity > PARADISE_IPI_SAMPLE_MAX_CAPACITY) {
        errno = EINVAL;
        return false;
    }
    struct ipi_sample_fetch_cmd cmd = {};
    cmd.buf = (uint64_t)(uintptr_t)out;
    cmd.max_samples = capacity;
    if (ioctl(fd, IPI_IOC_SAMPLE_FETCH, &cmd) != 0)
        return false;
    *fetched = cmd.fetched;
    if (dropped)
        *dropped = cmd.dropped;
    return true;
}

bool paradise_driver::ipi_sample_stats(paradise_ipi_sampler_stats *out)
{
    if (fd < 0) {
        errno = EBADF;
        return false;
    }
    if (!out) {
        errno = EINVAL;
        return false;
    }
    return ioctl(fd, IPI_IOC_SAMPLE_STATS, out) == 0;
}

bool paradise_driver::read(uintptr_t addr, void *buffer, size_t size)
{
    if (buffer == nullptr || this->pid <= 0 || fd < 0)
        return false;

    struct paradise_memory_rw_cmd cmd = {};
    cmd.pid = this->pid;
    cmd.src_va = addr;
    cmd.dst_va = (uintptr_t)buffer;
    cmd.size = size;

    return ioctl(fd, PARADISE_IOCTL_READ_MEMORY, &cmd) == 0;
}

bool paradise_driver::read_batch(const paradise_batch_read_item *items,
                                 uint32_t count, void *buffer,
                                 size_t buffer_size)
{
    if (fd < 0) {
        errno = EBADF;
        return false;
    }
    if (!items || !buffer || this->pid <= 0 || !count ||
        count > PARADISE_MAX_BATCH_READ || !buffer_size) {
        errno = EINVAL;
        return false;
    }

    const size_t capacity = buffer_size < PARADISE_BATCH_DATA_SIZE ?
        buffer_size : PARADISE_BATCH_DATA_SIZE;
    if ((uintptr_t)items > UINTPTR_MAX - count * sizeof(*items) ||
        (uintptr_t)buffer > UINTPTR_MAX - capacity) {
        errno = EINVAL;
        return false;
    }

    size_t total = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (!items[i].size ||
            items[i].size > PARADISE_BATCH_DATA_SIZE - total ||
            items[i].addr > UINTPTR_MAX - items[i].size) {
            errno = EINVAL;
            return false;
        }
        total += items[i].size;
    }
    if (total > capacity) {
        errno = EINVAL;
        return false;
    }

    struct paradise_batch_read_cmd cmd = {};
    cmd.pid = this->pid;
    cmd.count = count;
    cmd.items = (uintptr_t)items;
    cmd.buffer = (uintptr_t)buffer;
    cmd.buffer_size = (uint32_t)capacity;

    return ioctl(fd, PARADISE_IOCTL_BATCH_READ_MEMORY, &cmd) == 0;
}

bool paradise_driver::write(uintptr_t addr, void *buffer, size_t size)
{
    if (buffer == nullptr || this->pid <= 0 || fd < 0)
        return false;

    struct paradise_memory_rw_cmd cmd = {};
    cmd.pid = this->pid;
    cmd.src_va = (uintptr_t)buffer;
    cmd.dst_va = addr;
    cmd.size = size;

    return ioctl(fd, PARADISE_IOCTL_WRITE_MEMORY, &cmd) == 0;
}

bool paradise_driver::touch_init(int abs_screen_x, int abs_screen_y)
{
    touch_x_proportion = 0;
    touch_y_proportion = 0;
    if (fd < 0 || abs_screen_x <= 1 || abs_screen_y <= 1)
        return false;

    struct paradise_touch_init_cmd cmd = {};
    if (ioctl(fd, PARADISE_IOCTL_TOUCH_INIT, &cmd) != 0)
        return false;
    if (cmd.max_x <= 0 || cmd.max_y <= 0)
        return false;

    // Preserve the old Paradise mapping: sort screen dimensions, then use
    // integer (ABS maximum + 1) / screen size before multiplying coordinates.
    const int screen_x = abs_screen_x < abs_screen_y ? abs_screen_x : abs_screen_y;
    const int screen_y = abs_screen_x < abs_screen_y ? abs_screen_y : abs_screen_x;
    touch_x_proportion = (static_cast<uint64_t>(cmd.max_x) + 1) / screen_x;
    touch_y_proportion = (static_cast<uint64_t>(cmd.max_y) + 1) / screen_y;
    return touch_x_proportion != 0 && touch_y_proportion != 0;
}

bool paradise_driver::touch_down(int slot, int x, int y)
{
    if (slot < 0 || slot >= 10 || !touch_x_proportion || !touch_y_proportion)
        return false;
    return touch_event(PARADISE_TOUCH_DOWN,
                       static_cast<uint32_t>(x) * touch_x_proportion,
                       static_cast<uint32_t>(y) * touch_y_proportion, 1U << slot);
}

bool paradise_driver::touch_move(int slot, int x, int y)
{
    if (slot < 0 || slot >= 10 || !touch_x_proportion || !touch_y_proportion)
        return false;
    return touch_event(PARADISE_TOUCH_MOVE,
                       static_cast<uint32_t>(x) * touch_x_proportion,
                       static_cast<uint32_t>(y) * touch_y_proportion, 1U << slot);
}

bool paradise_driver::touch_up(int slot)
{
    if (slot < 0 || slot >= 10)
        return false;
    return touch_event(PARADISE_TOUCH_UP, 0, 0, 1U << slot);
}

bool paradise_driver::touch_event(uint32_t command, uint32_t x, uint32_t y,
                                  uint16_t mask)
{
    if (fd < 0)
        return false;

    struct paradise_touch_event_cmd cmd = {};
    cmd.type = command;
    cmd.x = x;
    cmd.y = y;
    cmd.slot_mask = mask;
    return ioctl(fd, PARADISE_IOCTL_TOUCH_EVENT, &cmd) == 0;
}

bool paradise_driver::msm_init(uint32_t width, uint32_t height, uint32_t refresh_hz)
{
    if (fd < 0)
        return msm_fail(EBADF);
    if (msm_frame)
        return msm_fail(EBUSY);
    if (!width || width > PARADISE_MSM_MAX_WIDTH || !height ||
        height > PARADISE_MSM_MAX_HEIGHT || !refresh_hz ||
        refresh_hz > PARADISE_MSM_MAX_REFRESH_HZ)
        return msm_fail(EINVAL);

    auto *frame = static_cast<paradise_msm_frame *>(calloc(1, sizeof(paradise_msm_frame)));
    if (!frame)
        return false;
    paradise_msm_open_req request{width, height, refresh_hz, 0};
    frame->fd = ioctl(fd, PARADISE_IOCTL_MSM_OPEN, &request);
    if (frame->fd < 0) {
        int saved = errno;
        free(frame);
        return msm_fail(saved);
    }
    paradise_msm_status status{};
    int error = 0;
    if (ioctl(frame->fd, PARADISE_IOCTL_MSM_INFO, &status) < 0)
        error = errno;
    else if (status.abi != PARADISE_MSM_ABI)
        error = EPROTONOSUPPORT;
    else if (!status.attached)
        error = ENODEV;
    if (error) {
        close(frame->fd);
        free(frame);
        return msm_fail(error);
    }
    msm_reset_frame(frame);
    frame->width = width;
    frame->height = height;
    msm_frame = frame;
    return true;
}

bool paradise_driver::msm_get_caps(paradise_msm_caps *caps_out)
{
    if (!caps_out)
        return msm_fail(EINVAL);
    *caps_out = {};
    if (fd < 0)
        return msm_fail(EBADF);
    paradise_msm_caps caps{};
    if (ioctl(fd, PARADISE_IOCTL_MSM_CAPS, &caps) < 0)
        return false;
    if (caps.abi != PARADISE_MSM_PIXEL_ABI)
        return msm_fail(EPROTONOSUPPORT);
    *caps_out = caps;
    return true;
}

bool paradise_driver::msm_submit_pixels(const void *pixels, uint32_t width, uint32_t height,
                                        uint32_t stride, uint64_t bytes, uint64_t *sequence_out)
{
    if (sequence_out)
        *sequence_out = 0;
    if (!msm_frame)
        return msm_fail(EBADF);
    if (msm_frame->recording)
        return msm_fail(EBUSY);
    if (!pixels || width != msm_frame->width || height != msm_frame->height ||
        stride < width * 4 || stride > PARADISE_MSM_MAX_WIDTH * 4 || (stride & 3) ||
        bytes != uint64_t(stride) * height || bytes > PARADISE_MSM_MAX_FRAME_BYTES ||
        uint64_t(reinterpret_cast<uintptr_t>(pixels)) > UINT64_MAX - bytes)
        return msm_fail(EINVAL);
    paradise_msm_pixel_frame frame{};
    frame.abi = PARADISE_MSM_PIXEL_ABI;
    frame.format = PARADISE_MSM_FORMAT_ARGB8888_PREMULTIPLIED;
    frame.width = width;
    frame.height = height;
    frame.stride = stride;
    frame.pixels = reinterpret_cast<uintptr_t>(pixels);
    frame.bytes = bytes;
    if (ioctl(msm_frame->fd, PARADISE_IOCTL_MSM_PIXEL_FRAME, &frame) < 0)
        return false;
    if (sequence_out)
        *sequence_out = frame.sequence;
    return true;
}

bool paradise_driver::msm_set_refresh_rate(uint32_t refresh_hz)
{
    if (!msm_frame)
        return msm_fail(EBADF);
    if (!refresh_hz || refresh_hz > PARADISE_MSM_MAX_REFRESH_HZ)
        return msm_fail(EINVAL);
    paradise_msm_refresh_config config{PARADISE_MSM_PIXEL_ABI, refresh_hz, {0, 0}};
    return ioctl(msm_frame->fd, PARADISE_IOCTL_MSM_SET_REFRESH, &config) == 0;
}

void paradise_driver::msm_close()
{
    if (msm_frame) {
        close(msm_frame->fd);
        free(msm_frame);
        msm_frame = nullptr;
    }
}

bool paradise_driver::msm_begin_frame(bool preserve_pixels)
{
    if (!msm_frame)
        return msm_fail(EBADF);
    if (msm_frame->recording)
        return msm_fail(EBUSY);
    msm_reset_frame(msm_frame);
    msm_frame->flags = preserve_pixels ? 0 : PARADISE_MSM_CLEAR;
    msm_frame->recording = true;
    return true;
}

bool paradise_driver::msm_cancel_frame()
{
    if (!msm_frame)
        return msm_fail(EBADF);
    msm_reset_frame(msm_frame);
    return true;
}

bool paradise_driver::msm_draw_line(int x, int y, int end_x, int end_y,
                                    uint32_t thickness, uint32_t argb)
{
    if (!msm_check_frame(msm_frame))
        return false;
    if (!msm_coordinate_valid(x) || !msm_coordinate_valid(y) ||
        !msm_coordinate_valid(end_x) || !msm_coordinate_valid(end_y) ||
        !thickness || thickness > 32)
        return msm_invalidate_frame(msm_frame, EINVAL);
    auto *command = msm_append_command(msm_frame, PARADISE_MSM_LINE, x, y, argb);
    if (!command)
        return false;
    command->x2 = end_x;
    command->y2 = end_y;
    command->thickness = thickness;
    return true;
}

bool paradise_driver::msm_draw_rectangle(int x, int y, int width, int height,
                                         uint32_t thickness, uint32_t argb)
{
    return msm_rectangle(msm_frame, PARADISE_MSM_RECT, x, y, width, height, thickness, argb);
}

bool paradise_driver::msm_draw_filled_rectangle(int x, int y, int width, int height,
                                                uint32_t argb)
{
    return msm_rectangle(msm_frame, PARADISE_MSM_FILL, x, y, width, height, 0, argb);
}

bool paradise_driver::msm_draw_text(int x, int y, uint32_t scale, uint32_t argb, const char *text)
{
    if (!msm_check_frame(msm_frame))
        return false;
    if (!text || !msm_coordinate_valid(x) || !msm_coordinate_valid(y) || scale < 1 || scale > 8)
        return msm_invalidate_frame(msm_frame, EINVAL);
    size_t length = strnlen(text, 4097);
    if (length > 4096 || length > sizeof(msm_frame->text) - msm_frame->text_bytes)
        return msm_invalidate_frame(msm_frame, E2BIG);
    auto *command = msm_append_command(msm_frame, PARADISE_MSM_TEXT, x, y, argb);
    if (!command)
        return false;
    command->scale = scale;
    command->text_offset = msm_frame->text_bytes;
    command->text_bytes = length;
    memcpy(msm_frame->text + msm_frame->text_bytes, text, length);
    msm_frame->text_bytes += length;
    return true;
}

bool paradise_driver::msm_get_status(paradise_msm_status *status_out)
{
    if (!msm_frame)
        return msm_fail(EBADF);
    if (!status_out)
        return msm_fail(EINVAL);
    return ioctl(msm_frame->fd, PARADISE_IOCTL_MSM_INFO, status_out) == 0;
}

bool paradise_driver::msm_get_refresh_status(paradise_msm_refresh_status *status_out)
{
    if (!msm_frame)
        return msm_fail(EBADF);
    if (!status_out)
        return msm_fail(EINVAL);
    return ioctl(msm_frame->fd, PARADISE_IOCTL_MSM_REFRESH_INFO, status_out) == 0;
}

bool paradise_driver::msm_hide()
{
    if (!msm_frame)
        return msm_fail(EBADF);
    return ioctl(msm_frame->fd, PARADISE_IOCTL_MSM_HIDE) == 0;
}

bool paradise_driver::msm_upload_glyph(const paradise_msm_glyph *glyph)
{
    if (!msm_frame)
        return msm_fail(EBADF);
    if (!glyph)
        return msm_fail(EINVAL);
    return ioctl(msm_frame->fd, PARADISE_IOCTL_MSM_GLYPH, glyph) == 0;
}

bool paradise_driver::msm_end_frame(uint64_t *sequence_out)
{
    if (!msm_check_frame(msm_frame))
        return false;
    paradise_msm_status before{};
    if (sequence_out && !msm_get_status(&before))
        return false;

    size_t offset = sizeof(paradise_msm_packet) + msm_frame->count * sizeof(paradise_msm_command);
    size_t bytes = offset + msm_frame->text_bytes;
    auto *packet = static_cast<paradise_msm_packet *>(calloc(1, bytes));
    if (!packet)
        return false;
    packet->magic = PARADISE_MSM_MAGIC;
    packet->version = PARADISE_MSM_ABI;
    packet->bytes = bytes;
    packet->commands = msm_frame->count;
    packet->flags = msm_frame->flags;
    auto *commands = reinterpret_cast<paradise_msm_command *>(packet + 1);
    memcpy(commands, msm_frame->commands, msm_frame->count * sizeof(*commands));
    for (uint32_t i = 0; i < msm_frame->count; ++i) {
        if (commands[i].op == PARADISE_MSM_TEXT)
            commands[i].text_offset += offset;
    }
    memcpy(reinterpret_cast<unsigned char *>(packet) + offset, msm_frame->text, msm_frame->text_bytes);
    ssize_t result;
    do {
        result = ::write(msm_frame->fd, packet, bytes);
    } while (result < 0 && errno == EINTR);
    int saved = errno;
    free(packet);
    if (result < 0)
        return msm_fail(saved);
    if (static_cast<size_t>(result) != bytes)
        return msm_invalidate_frame(msm_frame, EIO);
    msm_reset_frame(msm_frame);
    if (sequence_out)
        *sequence_out = before.published + 1;
    return true;
}

bool paradise_driver::hwbp_set(const paradise_bp_point_config *points,
                               size_t point_count)
{
    if (fd < 0 || this->pid <= 0 || !points || point_count == 0 ||
        point_count > PARADISE_HWBP_MAX_POINTS)
        return false;

    paradise_bp_config cmd{};
    cmd.tgid = this->pid;
    cmd.point_count = static_cast<uint32_t>(point_count);
    for (size_t i = 0; i < point_count; ++i) {
        if (!points[i].address ||
            (points[i].type != PARADISE_HWBP_READ &&
             points[i].type != PARADISE_HWBP_WRITE &&
             points[i].type != PARADISE_HWBP_READ_WRITE &&
             points[i].type != PARADISE_HWBP_EXECUTE) ||
            points[i].length < 1 || points[i].length > 8 ||
            points[i].scope > PARADISE_HWBP_ALL_THREADS)
            return false;
        cmd.points[i] = points[i];
    }
    return ioctl(fd, PARADISE_IOCTL_HWBP_SET, &cmd) == 0;
}

bool paradise_driver::hwbp_remove()
{
    int unused = 0;

    if (fd < 0)
        return false;
    return ioctl(fd, PARADISE_IOCTL_HWBP_REMOVE, &unused) == 0;
}

bool paradise_driver::hwbp_get_config(paradise_bp_config *config_out)
{
    paradise_bp_config cmd{};

    if (fd < 0 || !config_out)
        return false;
    if (ioctl(fd, PARADISE_IOCTL_HWBP_GET_CONFIG, &cmd) != 0)
        return false;
    *config_out = cmd;
    return true;
}

bool paradise_driver::hwbp_get_records(uint32_t point_index,
                                       uint32_t start_index,
                                       paradise_bp_record *records,
                                       uint32_t capacity,
                                       uint32_t *count_out)
{
    if (fd < 0 || !records || !count_out ||
        point_index >= PARADISE_HWBP_MAX_POINTS ||
        start_index >= PARADISE_HWBP_MAX_RECORDS || capacity == 0 ||
        capacity > PARADISE_HWBP_MAX_RECORDS)
        return false;

    paradise_bp_records_cmd cmd{};
    cmd.point_index = point_index;
    cmd.start_index = start_index;
    cmd.capacity = capacity;
    cmd.records = records;
    if (ioctl(fd, PARADISE_IOCTL_HWBP_GET_RECORDS, &cmd) != 0)
        return false;
    *count_out = cmd.count;
    return true;
}

bool paradise_driver::hwbp_set_record(uint32_t point_index,
                                      uint32_t record_index,
                                      const paradise_bp_record *record)
{
    if (fd < 0 || !record || point_index >= PARADISE_HWBP_MAX_POINTS ||
        record_index >= PARADISE_HWBP_MAX_RECORDS)
        return false;

    paradise_bp_record_cmd cmd{};
    cmd.point_index = point_index;
    cmd.record_index = record_index;
    cmd.record = *record;
    return ioctl(fd, PARADISE_IOCTL_HWBP_SET_RECORD, &cmd) == 0;
}

bool paradise_driver::hwbp_clear_records(int32_t point_index)
{
    if (fd < 0 || point_index < -1 ||
        point_index >= PARADISE_HWBP_MAX_POINTS)
        return false;

    paradise_bp_clear_records_cmd cmd{};
    cmd.point_index = point_index;
    return ioctl(fd, PARADISE_IOCTL_HWBP_CLEAR_RECORDS, &cmd) == 0;
}

bool paradise_driver::ptebp_set(const paradise_bp_point_config *points,
                               size_t point_count)
{
    if (fd < 0 || this->pid <= 0 || !points || point_count == 0 ||
        point_count > PARADISE_PTEBP_MAX_POINTS)
        return false;

    paradise_bp_config cmd{};
    cmd.tgid = this->pid;
    cmd.point_count = static_cast<uint32_t>(point_count);
    for (size_t i = 0; i < point_count; ++i) {
        if (!points[i].address ||
            points[i].type != PARADISE_HWBP_EXECUTE ||
            points[i].length != 4 ||
            points[i].scope > PARADISE_HWBP_ALL_THREADS)
            return false;
        cmd.points[i] = points[i];
    }
    return ioctl(fd, PARADISE_IOCTL_PTEBP_SET, &cmd) == 0;
}

bool paradise_driver::ptebp_remove()
{
    int unused = 0;

    if (fd < 0)
        return false;
    return ioctl(fd, PARADISE_IOCTL_PTEBP_REMOVE, &unused) == 0;
}

bool paradise_driver::ptebp_get_config(paradise_bp_config *config_out)
{
    paradise_bp_config cmd{};

    if (fd < 0 || !config_out)
        return false;
    if (ioctl(fd, PARADISE_IOCTL_PTEBP_GET_CONFIG, &cmd) != 0)
        return false;
    *config_out = cmd;
    return true;
}

bool paradise_driver::ptebp_get_records(uint32_t point_index,
                                       uint32_t start_index,
                                       paradise_bp_record *records,
                                       uint32_t capacity,
                                       uint32_t *count_out)
{
    if (fd < 0 || !records || !count_out ||
        point_index >= PARADISE_PTEBP_MAX_POINTS ||
        start_index >= PARADISE_PTEBP_MAX_RECORDS || capacity == 0 ||
        capacity > PARADISE_PTEBP_MAX_RECORDS)
        return false;

    paradise_bp_records_cmd cmd{};
    cmd.point_index = point_index;
    cmd.start_index = start_index;
    cmd.capacity = capacity;
    cmd.records = records;
    if (ioctl(fd, PARADISE_IOCTL_PTEBP_GET_RECORDS, &cmd) != 0)
        return false;
    *count_out = cmd.count;
    return true;
}

bool paradise_driver::ptebp_set_record(uint32_t point_index,
                                      uint32_t record_index,
                                      const paradise_bp_record *record)
{
    if (fd < 0 || !record || point_index >= PARADISE_PTEBP_MAX_POINTS ||
        record_index >= PARADISE_PTEBP_MAX_RECORDS)
        return false;

    paradise_bp_record_cmd cmd{};
    cmd.point_index = point_index;
    cmd.record_index = record_index;
    cmd.record = *record;
    return ioctl(fd, PARADISE_IOCTL_PTEBP_SET_RECORD, &cmd) == 0;
}

bool paradise_driver::ptebp_clear_records(int32_t point_index)
{
    if (fd < 0 || point_index < -1 ||
        point_index >= PARADISE_PTEBP_MAX_POINTS)
        return false;

    paradise_bp_clear_records_cmd cmd{};
    cmd.point_index = point_index;
    return ioctl(fd, PARADISE_IOCTL_PTEBP_CLEAR_RECORDS, &cmd) == 0;
}

bool paradise_driver::ptebp_get_coord_samples(
    uint64_t after_sequence, paradise_ptebp_coord_sample *samples,
    uint32_t capacity, uint32_t *count_out,
    uint64_t *newest_sequence_out)
{
    if (fd < 0 || !samples || !count_out || !newest_sequence_out ||
        capacity == 0 || capacity > PARADISE_PTEBP_MAX_COORD_SAMPLES)
        return false;

    paradise_ptebp_coord_samples_cmd cmd{};
    cmd.after_sequence = after_sequence;
    cmd.capacity = capacity;
    cmd.samples = samples;
    if (ioctl(fd, PARADISE_IOCTL_PTEBP_GET_COORD_SAMPLES, &cmd) != 0)
        return false;
    *count_out = cmd.count;
    *newest_sequence_out = cmd.newest_sequence;
    return true;
}

bool paradise_driver::clonebp_set(
    const paradise_bp_point_config *points, size_t point_count)
{
    if (fd < 0 || this->pid <= 0 || !points || point_count == 0 ||
        point_count > PARADISE_CLONEBP_MAX_POINTS)
        return false;

    paradise_bp_config cmd{};
    cmd.tgid = this->pid;
    cmd.point_count = static_cast<uint32_t>(point_count);
    for (size_t i = 0; i < point_count; ++i) {
        if (!points[i].address || (points[i].address & 3U) ||
            points[i].type != PARADISE_HWBP_EXECUTE ||
            points[i].length != 4 ||
            points[i].scope > PARADISE_HWBP_ALL_THREADS ||
            points[i].reserved != 0)
            return false;
        cmd.points[i] = points[i];
    }
    return ioctl(fd, PARADISE_IOCTL_CLONEBP_SET, &cmd) == 0;
}

bool paradise_driver::clonebp_remove()
{
    int unused = 0;

    if (fd < 0)
        return false;
    return ioctl(fd, PARADISE_IOCTL_CLONEBP_REMOVE, &unused) == 0;
}

bool paradise_driver::clonebp_get_config(
    paradise_bp_config *config_out)
{
    paradise_bp_config cmd{};

    if (fd < 0 || !config_out)
        return false;
    if (ioctl(fd, PARADISE_IOCTL_CLONEBP_GET_CONFIG, &cmd) != 0)
        return false;
    *config_out = cmd;
    return true;
}

bool paradise_driver::clonebp_get_records(
    uint32_t point_index, uint32_t start_index,
    paradise_bp_record *records, uint32_t capacity,
    uint32_t *count_out)
{
    if (fd < 0 || !records || !count_out ||
        point_index >= PARADISE_CLONEBP_MAX_POINTS ||
        start_index >= PARADISE_CLONEBP_MAX_RECORDS || capacity == 0 ||
        capacity > PARADISE_CLONEBP_MAX_RECORDS)
        return false;

    paradise_bp_records_cmd cmd{};
    cmd.point_index = point_index;
    cmd.start_index = start_index;
    cmd.capacity = capacity;
    cmd.records = records;
    if (ioctl(fd, PARADISE_IOCTL_CLONEBP_GET_RECORDS, &cmd) != 0)
        return false;
    *count_out = cmd.count;
    return true;
}

bool paradise_driver::clonebp_set_record(
    uint32_t point_index, uint32_t record_index,
    const paradise_bp_record *record)
{
    if (fd < 0 || !record ||
        point_index >= PARADISE_CLONEBP_MAX_POINTS ||
        record_index >= PARADISE_CLONEBP_MAX_RECORDS)
        return false;

    paradise_bp_record_cmd cmd{};
    cmd.point_index = point_index;
    cmd.record_index = record_index;
    cmd.record = *record;
    return ioctl(fd, PARADISE_IOCTL_CLONEBP_SET_RECORD, &cmd) == 0;
}

bool paradise_driver::clonebp_clear_records(int32_t point_index)
{
    if (fd < 0 || point_index < -1 ||
        point_index >= PARADISE_CLONEBP_MAX_POINTS)
        return false;

    paradise_bp_clear_records_cmd cmd{};
    cmd.point_index = point_index;
    return ioctl(fd, PARADISE_IOCTL_CLONEBP_CLEAR_RECORDS, &cmd) == 0;
}

bool paradise_driver::udp_capture_init(uint16_t min_payload,
                                       uint16_t max_payload)
{
    if (fd < 0) {
        errno = EBADF;
        return false;
    }
    const uint16_t min_len = min_payload ? min_payload : 16;
    const uint16_t max_len = max_payload ? max_payload : PARADISE_UDP_MAX_PAYLOAD;
    if (pid <= 0 || max_len > PARADISE_UDP_MAX_PAYLOAD || min_len > max_len) {
        errno = EINVAL;
        return false;
    }

    paradise_udp_init_req req{};
    req.pid = pid;
    req.min_payload = min_payload;
    req.max_payload = max_payload;
    return ioctl(fd, PARADISE_IOCTL_UDP_INIT, &req) == 0;
}

bool paradise_driver::udp_capture_bind_fd(int target_fd,
                                          paradise_udp_bind_req *result_out)
{
    if (result_out)
        *result_out = {};
    if (fd < 0) {
        errno = EBADF;
        return false;
    }
    if (pid <= 0 || target_fd < 0) {
        errno = EINVAL;
        return false;
    }

    paradise_udp_bind_req req{};
    req.version = PARADISE_UDP_BIND_ABI_VERSION;
    req.pid = pid;
    req.target_fd = target_fd;
    if (ioctl(fd, PARADISE_IOCTL_UDP_BIND_FD, &req) != 0)
        return false;
    if (result_out)
        *result_out = req;
    return true;
}

bool paradise_driver::udp_capture_read(paradise_udp_packet *packets,
                                       uint32_t capacity,
                                       paradise_udp_read_req *result_out)
{
    if (result_out)
        *result_out = {};
    if (fd < 0) {
        errno = EBADF;
        return false;
    }
    if (!packets || !result_out || !capacity || capacity > PARADISE_UDP_READ_MAX) {
        errno = EINVAL;
        return false;
    }

    paradise_udp_read_req req{};
    req.version = PARADISE_UDP_READ_ABI_VERSION;
    req.buf = reinterpret_cast<uintptr_t>(packets);
    req.max_count = capacity;
    if (ioctl(fd, PARADISE_IOCTL_UDP_READ, &req) != 0)
        return false;
    *result_out = req;
    return true;
}

bool paradise_driver::udp_capture_stop()
{
    if (fd < 0) {
        errno = EBADF;
        return false;
    }
    return ioctl(fd, PARADISE_IOCTL_UDP_STOP) == 0;
}
