// The parts of libnx the front end (ui/) uses, on a PC: threads and locks on pthreads, a scripted
// controller and touch screen (harness.cpp), no network. For tests/ui only.
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;
typedef u32 Result; typedef u32 Handle;
#define R_SUCCEEDED(r) ((r) == 0)
#define R_FAILED(r) ((r) != 0)
#define BIT(n) (1U << (n))
#define BITL(n) (1UL << (n))
#define CUR_PROCESS_HANDLE 0xFFFF8001u
#define FS_MAX_PATH 0x301

typedef struct { pthread_t t; void (*fn)(void *); void *arg; } Thread;
static inline void *shim_thread_(void *p) { Thread *t = (Thread *)p; t->fn(t->arg); return NULL; }
static inline Result threadCreate(Thread *t, void (*fn)(void *), void *arg, void *, size_t, int, int) { t->fn = fn; t->arg = arg; return 0; }
static inline Result threadStart(Thread *t) { return pthread_create(&t->t, NULL, shim_thread_, t) ? 1 : 0; }
static inline Result threadWaitForExit(Thread *t) { return pthread_join(t->t, NULL) ? 1 : 0; }
static inline Result threadClose(Thread *) { return 0; }
typedef pthread_mutex_t Mutex; typedef pthread_cond_t CondVar;
static inline void mutexInit(Mutex *m) { pthread_mutex_init(m, NULL); }
static inline void mutexLock(Mutex *m) { pthread_mutex_lock(m); }
static inline void mutexUnlock(Mutex *m) { pthread_mutex_unlock(m); }
static inline void condvarInit(CondVar *c) { pthread_cond_init(c, NULL); }
static inline Result condvarWait(CondVar *c, Mutex *m) { return pthread_cond_wait(c, m); }
static inline Result condvarWakeAll(CondVar *c) { return pthread_cond_broadcast(c); }
static inline void svcSleepThread(s64 ns) { struct timespec t = {(time_t)(ns / 1000000000), (long)(ns % 1000000000)}; nanosleep(&t, NULL); }
enum { InfoType_CoreMask = 0 };
static inline Result svcGetInfo(u64 *out, u32, Handle, u64) { *out = 0xF; return 0; }
static inline u32 svcGetCurrentProcessorNumber(void) { return 0; }
static inline u64 armGetSystemTick(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000ull + (u64)t.tv_nsec; }
static inline u64 armTicksToNs(u64 t) { return t; }

typedef enum {
  HidNpadButton_A = BITL(0), HidNpadButton_B = BITL(1), HidNpadButton_X = BITL(2), HidNpadButton_Y = BITL(3),
  HidNpadButton_StickL = BITL(4), HidNpadButton_StickR = BITL(5), HidNpadButton_L = BITL(6), HidNpadButton_R = BITL(7),
  HidNpadButton_ZL = BITL(8), HidNpadButton_ZR = BITL(9), HidNpadButton_Plus = BITL(10), HidNpadButton_Minus = BITL(11),
  HidNpadButton_Left = BITL(12), HidNpadButton_Up = BITL(13), HidNpadButton_Right = BITL(14), HidNpadButton_Down = BITL(15),
  HidNpadButton_StickLLeft = BITL(16), HidNpadButton_StickLUp = BITL(17), HidNpadButton_StickLRight = BITL(18), HidNpadButton_StickLDown = BITL(19),
  HidNpadButton_StickRLeft = BITL(20), HidNpadButton_StickRUp = BITL(21), HidNpadButton_StickRRight = BITL(22), HidNpadButton_StickRDown = BITL(23),
  HidNpadButton_LeftSL = BITL(24), HidNpadButton_LeftSR = BITL(25), HidNpadButton_RightSL = BITL(26), HidNpadButton_RightSR = BITL(27),
} HidNpadButton;
typedef enum { HidNpadIdType_No1 = 0, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4, HidNpadIdType_Handheld = 0x20 } HidNpadIdType;
typedef enum { HidNpadStyleTag_NpadFullKey = BIT(0), HidNpadStyleTag_NpadHandheld = BIT(1), HidNpadStyleTag_NpadJoyDual = BIT(2),
  HidNpadStyleTag_NpadJoyLeft = BIT(3), HidNpadStyleTag_NpadJoyRight = BIT(4), HidNpadStyleSet_NpadStandard = 0x1F } HidNpadStyleTag;
#define JOYSTICK_MAX 0x7FFF
typedef struct { s32 x, y; } HidAnalogStickState;
typedef struct { int player; u64 cur, old; u32 style; HidAnalogStickState stick[2]; } PadState;
#ifdef __cplusplus
extern "C" {
#endif
void shim_pad(PadState *p);  // harness.cpp: the script's buttons
int shim_touch(float *x, float *y);
#ifdef __cplusplus
}
#endif
static inline void padConfigureInput(u32, u32) {}
#define padInitialize(p, id, ...) shim_pad_init(p, id)
static inline void shim_pad_init(PadState *p, int id) { memset(p, 0, sizeof *p); p->player = id == HidNpadIdType_Handheld ? 0 : id; }
static inline void padUpdate(PadState *p) { p->old = p->cur; shim_pad(p); }
static inline u64 padGetButtons(const PadState *p) { return p->cur; }
static inline u64 padGetButtonsDown(const PadState *p) { return p->cur & ~p->old; }
static inline u32 padGetStyleSet(const PadState *p) { return p->style; }
static inline bool padIsConnected(const PadState *p) { return p->style != 0; }
static inline HidAnalogStickState padGetStickPos(const PadState *p, unsigned i) { return p->stick[i]; }
typedef struct { u32 x, y; } HidTouchState;
typedef struct { s32 count; HidTouchState touches[16]; } HidTouchScreenState;
static inline void hidInitializeTouchScreen(void) {}
static inline size_t hidGetTouchScreenStates(HidTouchScreenState *s, size_t) {
  float x, y; s->count = shim_touch(&x, &y); s->touches[0].x = (u32)x; s->touches[0].y = (u32)y; return 1; }
typedef struct { u32 v; } HidVibrationDeviceHandle;
typedef struct { float amp_low, freq_low, amp_high, freq_high; } HidVibrationValue;
static inline Result hidInitializeVibrationDevices(HidVibrationDeviceHandle *, s32, HidNpadIdType, HidNpadStyleTag) { return 0; }
static inline Result hidSendVibrationValues(const HidVibrationDeviceHandle *, const HidVibrationValue *, s32) { return 0; }
typedef struct { struct { s8 player_count_min, player_count_max; } hdr; } HidLaControllerSupportArg;
typedef struct { s8 player_count; } HidLaControllerSupportResultInfo;
static inline void hidLaCreateControllerSupportArg(HidLaControllerSupportArg *a) { memset(a, 0, sizeof *a); }
static inline Result hidLaShowControllerSupport(HidLaControllerSupportResultInfo *, const HidLaControllerSupportArg *) { return 0; }
static inline Result hidLaShowControllerSupportForSystem(HidLaControllerSupportResultInfo *, const HidLaControllerSupportArg *, bool) { return 0; }

typedef struct { int unused; } SwkbdConfig;
static inline Result swkbdCreate(SwkbdConfig *, s32) { return 0; }
static inline void swkbdClose(SwkbdConfig *) {}
static inline void swkbdConfigMakePresetDefault(SwkbdConfig *) {}
static inline void swkbdConfigSetHeaderText(SwkbdConfig *, const char *) {}
static inline void swkbdConfigSetGuideText(SwkbdConfig *, const char *) {}
static inline void swkbdConfigSetInitialText(SwkbdConfig *, const char *) {}
static inline void swkbdConfigSetStringLenMax(SwkbdConfig *, u32) {}
static inline Result swkbdShow(SwkbdConfig *, char *out, size_t n) { strncpy(out, "halo", n); return 0; }

typedef enum { NifmServiceType_User = 1 } NifmServiceType;
typedef int NifmInternetConnectionType;
typedef enum { NifmInternetConnectionStatus_Connected = 4 } NifmInternetConnectionStatus;
static inline Result nifmInitialize(NifmServiceType) { return 1; }
static inline void nifmExit(void) {}
static inline Result nifmGetInternetConnectionStatus(NifmInternetConnectionType *, u32 *, NifmInternetConnectionStatus *) { return 1; }
static inline Result setInitialize(void) { return 0; }
static inline void setExit(void) {}
static inline Result setGetSystemLanguage(u64 *c) { *c = 0; memcpy(c, "en-GB", 5); return 0; }
typedef struct { u16 year; u8 month, day, hour, minute, second; } TimeCalendarTime;
typedef struct { int unused; } TimeCalendarAdditionalInfo;
static inline Result timeToCalendarTimeWithMyRule(u64, TimeCalendarTime *, TimeCalendarAdditionalInfo *) { return 1; }
typedef struct { int unused; } FsFileSystem;
typedef struct { u64 created, modified, accessed; u8 is_valid; } FsTimeStampRaw;
static inline int fsdevTranslatePath(const char *, FsFileSystem **, char *) { return -1; }
static inline Result fsFsGetFileTimeStampRaw(FsFileSystem *, const char *, FsTimeStampRaw *) { return 1; }
static inline bool appletMainLoop(void) { return true; }
static inline Result romfsInit(void) { return 0; }
static inline Result romfsExit(void) { return 0; }
static inline bool envHasNextLoad(void) { return true; }
static inline Result envSetNextLoad(const char *, const char *) { return 1; }
enum { BsdServiceType_Auto = 3 };
typedef struct { u32 tcp_tx_buf_size, tcp_rx_buf_size, tcp_tx_buf_max_size, tcp_rx_buf_max_size, udp_tx_buf_size, udp_rx_buf_size, sb_efficiency, num_bsd_sessions, bsd_service_type; } SocketInitConfig;
static inline const SocketInitConfig *socketGetDefaultInitConfig(void) { static const SocketInitConfig c = {}; return &c; }
static inline Result socketInitialize(const SocketInitConfig *) { return 1; }  // no network
static inline Result socketInitializeDefault(void) { return 1; }
static inline void socketExit(void) {}
