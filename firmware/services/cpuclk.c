/*
 * cpuclk.c -- core B's clock while playing (cpuclk.h; docs/CPU_CLOCK.md).
 *
 * Contexts: cpuclk_point_for(), cpuclk_arm(), cpuclk_poll() and cpuclk_boot() run in the main loop;
 * cpuclk_may() and cpuclk_switch() run from core A's SysTick (audio.c audio_tick: core B asked at
 * a track open, so a main loop held up by the storage never holds up the switch) or from the main
 * loop (audio.c: back to the UI point at a stop). Nothing here logs or touches the eMMC from the
 * SysTick: the switch leaves a record, the main loop writes it out.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cpuclk.h"
#include "bootcrumb.h"
#include "config.h"
#include "log.h"
#include "watchdog.h"
#include "audio/selftest_kernel.h"
#include "coreb/eq.h"
#include "drivers/clock.h"
#include "drivers/panel_io.h"
#include "services/ovl.h"              /* OVL_TEXT: functions in overlays */

#define REG(a)       (*(volatile uint32_t *)(a))
#define SYST_CSR     REG(0xE000E010u)
#define SYST_RVR     REG(0xE000E014u)
#define SYST_CVR     REG(0xE000E018u)
#define CRU_CON1     REG(0x40180004u)
#define PLL_LOCK     (1u << 10)
#define I2S_DMA_CH   5u                    /* audio.c DMA_CH: runs on while the PLL locks */

/* The record (bootcrumb sector 1 words 6, 7): status = 0xC1 << 24 | failed stage << 16 | boots that
 * passed << 8 | boots that tried; armed = 0xA1000000 | ST_ARMED while a switch and its self-test are
 * in flight (a boot that ends then is found by the next: ST_DIED). */
#define REC_TAG      0xC1000000u
#define REC_ARMED    (0xA1000000u | ST_ARMED)
#define REC_PERIPH   (0xA1000000u | ST_PERIPH)   /* the boot gating in flight (cpuclk_prepare) */

static uint32_t s_rec;                     /* the status word as now */
static int s_armed;                        /* this boot: the record says "in flight", the point may be used */
static int s_admitted;                     /* this boot: the self-test passed */
static unsigned s_failed;                  /* the stage the point failed at (this boot or the record), 0 = none */
static int s_arm_logged;
static uint32_t s_wait_ms;                 /* when a switch first had to wait (cpuclk_may) */
static uint32_t s_a_code_ref, s_a_code_words, s_b_code_ref;

/* what the SysTick side left for the main loop */
static volatile uint32_t s_sw_seq, s_sw_logged;
static clock_switch_t s_sw;
static uint32_t s_sw_regs[30];
static volatile int s_persist;             /* 1 passed, 2 failed: the record to write */
static volatile uint32_t s_retime;         /* switches whose pclk users are not re-timed yet */
static volatile uint32_t s_deny_seq, s_deny_logged;
static volatile unsigned s_deny_why;
static volatile int s_deny_gate;           /* the clock (SDK gate id) that was too fast */
static volatile int s_off_boot;            /* refused for a too fast peripheral clock: off for this boot */

/* the self-test's numbers, for its log line */
static struct {
    uint32_t us, a_cyc, a_ticks, a_sig, a_march, a_code, unlock;
    uint32_t b_cyc, b_ticks, b_sig, b_high, b_high_kib, b_low, b_code, b_unlock;
    /* at the end of the wait for B (did it wake at all?): st_b_state, its state, the command it was
     * given, hold_seq / rel_seq (the 512 MB tester's failure, 2026-11-28, could not tell) */
    uint32_t b_st, b_as, b_cmd, b_hold, b_rel;
    unsigned stage;
    volatile int done;
} s_st;

static const char *const k_stage[ST_N] = {
    "ok", "armed", "core B did not hold", "the PLL did not lock", "core A's clock", "core B's clock",
    "the PLL lost lock", "core A's datapath", "core B's datapath", "core A's LOW RAM",
    "core B's HIGH RAM", "core B's LOW RAM", "core A's code", "core B's code",
    "core B did not finish", "core B did not come back", "a boot died in the test",
    "the boot gating",
};

static const char *const k_why[] = {
    "", "cpu_b=96", "an earlier failure", "no boot trail", "the watchdog is not running",
    "a PLL-fed peripheral clock would be too fast", "USB output",
};

/* ---- which point ------------------------------------------------------------ */

/* Core-B QEMU instructions per output frame, the worst measured file of each format, software only
 * (a HIFI function can be off after its own self-test, docs/HIFI.md): ReChord docs/HIFI_PLAN.md
 * section 1 ("After" where measured) and docs/HIFI.md 6.2 (APE, ALAC: hifi=off). */
static uint32_t insn_per_frame(const as_track_t *t, uint32_t extra)
{
    static const uint16_t k_ape[5] = { 394, 616, 920, 2390, 10080 };   /* fast .. insane, 16/44.1 */

    switch (t->codec) {
    case AS_CODEC_FLAC:      return t->bits > 16u ? 163u : 137u;   /* 24/96, 16/44.1 software alone */
    case AS_CODEC_WAV: case AS_CODEC_AIFF: case AS_CODEC_AIFF_LE: case AS_CODEC_WAVF:
                             return 80u;                           /* before the PCM fix: the most */
    case AS_CODEC_MP3:       return 665u;                          /* 320 CBR, dense */
    case AS_CODEC_AAC:       return 1260u;                         /* HE-AAC v2 (the profile is not known here) */
    case AS_CODEC_ALAC:      return t->bits > 16u ? 424u : 332u;
    case AS_CODEC_VORBIS:    return 445u;                          /* q10, dense */
    case AS_CODEC_OPUS:      return 709u;                          /* 256k, dense */
    case AS_CODEC_WAVPACK:   return 595u;                          /* -hh, hybrid, float */
    case AS_CODEC_DSD:       return extra >= 4u ? 2014u : extra >= 2u ? 872u : 486u;   /* a 176.4 k (DSD256: 88.2 k) frame */
    case AS_CODEC_APE:
        if (extra >= 1000u && extra <= 5000u)
            return (uint32_t)k_ape[extra / 1000u - 1u] * (t->bits > 16u ? 104u : 100u) / 100u;
        return 10080u;
    case AS_CODEC_WMA:       return 260u;
    case AS_CODEC_WMAPRO:    return t->rate > 48000u ? 207u : 243u;
    case AS_CODEC_WMALOSSLESS: return t->bits > 16u ? 552u : 2520u;
    default:                 return 2520u;                          /* not measured: as the heaviest */
    }
}

unsigned cpuclk_point_for(as_track_t *t, uint32_t extra, int usb_out)
{
    /* the EQ's sections (coreb/eq.h: the presets' counts; Custom as all ten; Headphone as seven, what
     * Echo Library writes: core A's resident code has no room to count a Headphone file's) */
    static const uint8_t k_n[EQ_MODES] = EQ_PRESET_SECTIONS;
    uint32_t n = k_n[g_cfg.eq < EQ_MODES ? g_cfg.eq : 0u];

    /* core B works out from this how many EQ sections fit at the point it plays at (b_eq.c room) */
    t->eq = insn_per_frame(t, extra);
    if (g_cfg.cpu_b == CFG_CPU_B_96 || s_failed || usb_out)
        return CLOCK_POINT_UI;
    if (g_cfg.cpu_b == CFG_CPU_B_STOCK)
        return CLOCK_POINT_FLAC;
    /* device cycles a second at the UI point (the format, and the EQ as set; DSD, which runs no EQ, is
     * far over the line without it), against 60 % of 96 MHz (b_main.c choose_clock's line) */
    return (uint64_t)(t->eq + (n ? EQ_INSN_FRAME + n * EQ_INSN_SECTION : 0u)) *
           t->rate * CPUCLK_DEVICE_CPI_X100 / 100u > 96000000ull * 60u / 100u ? CLOCK_POINT_FLAC : CLOCK_POINT_UI;
}

/* ---- the record --------------------------------------------------------------- */

static unsigned rec_failed(uint32_t r) { return (r & 0xFF000000u) == REC_TAG ? (r >> 16) & 0xFFu : 0u; }
static unsigned rec_passed(uint32_t r) { return (r & 0xFF000000u) == REC_TAG ? (r >> 8) & 0xFFu : 0u; }
static unsigned rec_tried(uint32_t r)  { return (r & 0xFF000000u) == REC_TAG ? r & 0xFFu : 0u; }

static uint32_t rec_make(unsigned failed, unsigned passed, unsigned tried)
{
    return REC_TAG | (failed & 0xFFu) << 16 | (passed > 255u ? 255u : passed) << 8 | (tried > 255u ? 255u : tried);
}

void cpuclk_boot(void)
{
    uint32_t st = bootcrumb_hp(0), armed = bootcrumb_hp(1);

    s_rec = (st & 0xFF000000u) == REC_TAG ? st : rec_make(0, 0, 0);
    if (armed == REC_ARMED || armed == REC_PERIPH) {   /* the last boot ended inside a switch, its
                                                        * self-test, or the boot gating */
        s_rec = rec_make(armed == REC_PERIPH ? ST_PERIPH : ST_DIED, rec_passed(s_rec), rec_tried(s_rec));
        if (bootcrumb_hp_set(s_rec, 0) != 0)
            log_printf("cpuclk: the record could not be written");
    }
    s_failed = rec_failed(s_rec);
    if (armed == REC_ARMED || armed == REC_PERIPH) {   /* (the trace: what that boot was doing) */
        uint32_t t = g_clk_trace;

        /* C1C7nnnn: the gating at step nnnn (FFxx: after its steps); C1C800pp: a program's switch */
        log_printf("cpuclk: the last boot stopped in flight: trace %08x (step CRU+%06x)", (unsigned)t,
                   (unsigned)clock_periph_step_reg(t & 0xFFFFu));   /* (the steps' names: drivers/clock_rknanoc.c) */
    }
    g_clk_trace = 0;
    log_printf("cpuclk: cpu_b=%s, FLAC point: %u tried, %u passed%s%s%s",
               g_cfg.cpu_b == CFG_CPU_B_AUTO ? "auto" : g_cfg.cpu_b == CFG_CPU_B_STOCK ? "stock" : "96",
               rec_tried(s_rec), rec_passed(s_rec), s_failed ? "; failed at " : "",
               s_failed ? k_stage[s_failed < ST_N ? s_failed : 0] : "",
               s_failed ? ": off for this build (the UI point, 96 MHz)" : "");
    if (s_failed)
        log_printf("cpuclk: failed at %u", s_failed);   /* (the number, for the tools) */
}

int cpuclk_arm(void)
{
    extern const uint32_t _data_load_start[];
    unsigned why = 0;

    if (s_armed)
        return 0;
    if (g_cfg.cpu_b == CFG_CPU_B_96)
        why = 1;
    else if (s_failed)
        why = 2;
    else if (!bootcrumb_ok())
        why = 3;
    else if (s_off_boot)
        why = 5;                             /* (refused for it once this boot: cpuclk_poll) */
    if (!why) {
        s_a_code_words = (uint32_t)(_data_load_start - (const uint32_t *)0x03050000u);
        s_a_code_ref = st_sum((const volatile uint32_t *)0x03050000u, s_a_code_words);
        s_rec = rec_make(0, rec_passed(s_rec), rec_tried(s_rec) + 1u);
        if (bootcrumb_hp_set(s_rec, REC_ARMED) != 0)
            why = 3;
    }
    if (why) {
        if (!s_arm_logged)
            log_printf("cpuclk: FLAC point not armed: %s", k_why[why]);
        s_arm_logged = 1;
        return -1;
    }
    s_armed = 1;
    log_printf("cpuclk: FLAC point armed (on the eMMC until its self-test ends)");
    return 0;
}

int cpuclk_admitted(void)
{
    return s_admitted;
}

void cpuclk_b_loaded(uint32_t n)
{
    AS->st_code_words = n / 4u;
    s_b_code_ref = st_sum((const volatile uint32_t *)AS_B_RAM, n / 4u);
}

/* ---- the boot gating, before the FLAC point needs it ------------------------------
 * Device 2026-10-19 (round4): with stock's boot gates and the PLL-fed peripheral clocks moved to the
 * crystal at boot, the system DMA and the VOP read 0 (no sound, no picture); at the UI point the
 * ROM's PLL/8 clocks are 12 MHz and harmless, as round3 ran them. The FLAC point (PLL 1344) does need
 * them moved or gated (clock_periph_check), so they are, once a boot, at its first play: only with
 * cpu_b=auto|stock and no failure on record, the watchdog on (a hang ends in a reset), the I2S DMA
 * off (before the output starts: no gating step can stop a running block), the display idle, and
 * the gating in flight on the eMMC (a boot that ends inside it: ST_PERIPH at the next). Each step is
 * probed and undone if the DMA or the VOP stops answering (drivers/clock_rknanoc.c); dead anyway at
 * the end: everything rolled back, and the FLAC point off for this build (ST_PERIPH). */
#define DMA_CHEN (*(volatile uint32_t *)0x600003A0u)

static int s_periph;                       /* the gating ran this boot (whatever came of it) */

/* clock_periph_log's lines (up to ~40 of ~120 B when steps fail: more than the log's 4 KiB ring
 * holds at once) with the log written out every 12 lines, so none is dropped. */
static void periph_pr(const char *fmt, ...)
{
    static unsigned n;
    char line[160];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    log_printf("%s", line);
    if (++n % 12u == 0u)
        log_flush(NULL);
}

void cpuclk_prepare(void)
{
    int r;

    if (s_periph || g_cfg.cpu_b == CFG_CPU_B_96 || s_failed || !bootcrumb_ok() || !watchdog_running() ||
        (DMA_CHEN & (1u << I2S_DMA_CH)))
        return;                              /* (not now: the next track's queue tries again) */
    s_periph = 1;
    if (bootcrumb_hp_set(s_rec, REC_PERIPH) != 0) {
        log_printf("cpuclk: gating record not written: no gating, no FLAC point");
        return;
    }
    panel_io_sync();
    r = clock_periph_init();
    log_flush(NULL);                         /* (room for its lines) */
    clock_periph_log(periph_pr);
    if (r < 0) {
        s_failed = ST_PERIPH;
        s_rec = rec_make(ST_PERIPH, rec_passed(s_rec), rec_tried(s_rec));
        log_printf("cpuclk: failed at %u (%s): the FLAC point off for this build", ST_PERIPH, k_stage[ST_PERIPH]);
    }
    if (bootcrumb_hp_set(s_rec, 0) != 0)
        log_printf("cpuclk: the record could not be written");
}

/* ---- may we --------------------------------------------------------------------- */

static void deny(unsigned why)
{
    s_deny_why = why;
    s_deny_seq++;
}

int cpuclk_may(unsigned want)
{
    if (want == CLOCK_POINT_UI || want >= CLOCK_POINTS)
        return want == CLOCK_POINT_UI;
    if (s_off_boot) {                        /* (refused once this boot: the record cleared, s_armed 0) */
        deny(5);
        return 0;
    }
    if (g_cfg.cpu_b == CFG_CPU_B_96 || s_failed || !s_armed || !bootcrumb_ok()) {
        deny(g_cfg.cpu_b == CFG_CPU_B_96 ? 1u : s_failed ? 2u : 3u);
        return 0;
    }
    if (!watchdog_running()) {               /* (a hang in the switch must end in a reset) */
        uint32_t now = time_ms();

        if (!s_wait_ms)
            s_wait_ms = time_stamp(now);
        if (now - s_wait_ms < 3000u)
            return -1;
        deny(4);
        return 0;
    }
    s_wait_ms = 0;
    if ((s_deny_gate = clock_periph_check(1344000000u)) >= 0) {
        s_off_boot = 1;
        deny(5);
        return 0;
    }
    return 1;
}

/* ---- the self-test ------------------------------------------------------------- */

static int lock_ok(void)
{
    return (CRU_CON1 & PLL_LOCK) != 0;
}

/* Core A's clock against the 24 MHz timer: its SysTick's cycles over 4 ms, within one reload. */
static void measure_a(uint32_t *cyc, uint32_t *ticks)
{
    uint32_t m, c0, c1, t0, need = clock_core_hz() / 250u + clock_core_hz() / 2000u;

    __asm__ volatile ("mrs %0, primask\n cpsid i" : "=r" (m) :: "memory");
    c0 = SYST_CVR;
    if (c0 < need) {                          /* too close to the reload: past it first */
        while (SYST_CVR <= c0)
            ;
        c0 = SYST_CVR;
    }
    t0 = clock_timer_now();
    while (clock_timer_ticks(t0, clock_timer_now()) < 96000u)
        ;
    c1 = SYST_CVR;
    *ticks = clock_timer_ticks(t0, clock_timer_now());
    *cyc = c0 > c1 ? c0 - c1 : 0u;
    __asm__ volatile ("msr primask, %0" :: "r" (m) : "memory");
}

/* within 0.5 %: |cyc * 24 MHz / ticks - hz| <= hz / 200 */
static int freq_ok(uint32_t cyc, uint32_t ticks, uint32_t hz)
{
    uint64_t meas = ticks ? (uint64_t)cyc * 24000000u / ticks : 0u;
    uint64_t d = meas > hz ? meas - hz : hz - meas;

    return ticks && d * 200u <= hz;
}

/* The error in parts per million, signed. Unsigned division and a sign: a signed 64-bit division would pull
 * in libgcc's __aeabi_ldivmod (160 B of resident code for this log line alone; core A cleanup item 3). */
static int32_t ppm(uint32_t cyc, uint32_t ticks, uint32_t hz)
{
    uint64_t meas = ticks ? (uint64_t)cyc * 24000000u / ticks : 0u;
    uint64_t d = meas > hz ? meas - hz : hz - meas;
    int32_t p;

    if (!hz)
        return 0;
    p = (int32_t)(d * 1000000u / hz);
    return meas >= hz ? p : -p;
}

/* Both halves at once (B started first, then A's half; B's verdicts read after both). */
static unsigned selftest(void)
{
    static volatile uint32_t ten = 10u;
    uint32_t buf[64], t0, t_start, unlock = 0;
    unsigned stage = ST_OK;

    t_start = clock_timer_now();
    AS->st_b_state = 0;
    AS->st_b_unlock = 0;
    __asm__ volatile ("dmb" ::: "memory");
    AS->cmd = AS_CMD_SELFTEST;
    as_ping_b();
    unlock += !lock_ok();
    measure_a(&s_st.a_cyc, &s_st.a_ticks);
    unlock += !lock_ok();
    s_st.a_sig = st_kernel(ST_KERNEL_SEED, ST_KERNEL_ITERS, buf, &ten);
    unlock += !lock_ok();
    s_st.a_march = st_march2_keep((volatile uint32_t *)ST_LOW_A, ST_LOW_BYTES / 4u, buf);   /* (buf: free now) */
    unlock += !lock_ok();
    s_st.a_code = st_sum((const volatile uint32_t *)0x03050000u, s_a_code_words);
    unlock += !lock_ok();
    /* B's half: up to 300 ms on the 24 MHz timer (A's own SysTick is not counting meanwhile) */
    for (t0 = clock_timer_now(); AS->st_b_state != 2u || AS->cmd != AS_CMD_NONE; )
        if (clock_timer_ticks(t0, clock_timer_now()) > 300000u * 24u)
            break;
    s_st.unlock = unlock;
    s_st.b_st = AS->st_b_state;
    s_st.b_as = AS->state;
    s_st.b_cmd = AS->cmd;
    s_st.b_hold = AS->hold_seq;
    s_st.b_rel = AS->rel_seq;
    s_st.b_cyc = AS->st_b_cyc;
    s_st.b_ticks = AS->st_b_ticks;
    s_st.b_sig = AS->st_b_sig;
    s_st.b_high = AS->st_b_high;
    s_st.b_high_kib = AS->st_b_high_words / 256u;
    s_st.b_low = AS->st_b_low;
    s_st.b_code = AS->st_b_code;
    s_st.b_unlock = AS->st_b_unlock;
    if (AS->st_b_state != 2u)
        stage = ST_B_TIMEOUT;
    else if (!freq_ok(s_st.a_cyc, s_st.a_ticks, clock_core_hz()))
        stage = ST_A_FREQ;
    else if (!freq_ok(s_st.b_cyc, s_st.b_ticks, clock_core_b_hz()))
        stage = ST_B_FREQ;
    else if (unlock || s_st.b_unlock || !lock_ok())
        stage = ST_UNLOCK;
    else if (s_st.a_sig != ST_KERNEL_SIG)
        stage = ST_A_KERNEL;
    else if (s_st.b_sig != ST_KERNEL_SIG)
        stage = ST_B_KERNEL;
    else if (s_st.a_march)
        stage = ST_A_MARCH;
    else if (s_st.b_high)
        stage = ST_B_MARCH_HIGH;
    else if (s_st.b_low)
        stage = ST_B_MARCH_LOW;
    else if (s_st.a_code != s_a_code_ref)
        stage = ST_A_CODE;
    else if (s_st.b_code != s_b_code_ref || !AS->st_code_words)
        stage = ST_B_CODE;
    s_st.us = clock_timer_ticks(t_start, clock_timer_now()) / 24u;
    s_st.stage = stage;
    s_st.done = 1;
    return stage;
}

/* ---- the switch ------------------------------------------------------------------ */

static void sw_record(void)
{
    clock_regs(s_sw_regs);
    s_sw_seq++;
    s_retime++;
}

int cpuclk_switch(unsigned want, int b_held)
{
    int r, test = want == CLOCK_POINT_FLAC && !s_admitted;
    unsigned stage = ST_OK;

    if (want >= CLOCK_POINTS || want == clock_point())
        return ST_OK;
    if (test && !b_held)
        return ST_PARK;                        /* the first one needs core B for its half */
    if (test)
        clock_hold_begin();                    /* (the self-test keeps core A in here for a while) */
    r = clock_set_point(want, 1u << I2S_DMA_CH, &s_sw);
    sw_record();
    if (r != CLOCK_SW_OK) {
        stage = ST_LOCK;
    } else if (test) {
        stage = selftest();
        if (stage != ST_OK)              /* (no sw_record: the switch's register lines stay the FLAC point's,
                                          * which a failure's log needs; they used to show the UI point's) */
            clock_set_point(CLOCK_POINT_UI, 1u << I2S_DMA_CH, &s_sw);
    }
    if (test)
        clock_hold_end();
    clock_timer_close();                       /* (stock's boot state: TIMER0 gated) */
    if (stage == ST_OK && test) {
        s_admitted = 1;
        s_persist = 1;
    } else if (stage != ST_OK) {
        cpuclk_fail(stage);
    }
    return stage;
}

void cpuclk_fail(unsigned stage)
{
    if (!s_failed)
        s_failed = stage;
    s_persist = 2;
}

/* ---- the main loop's side ------------------------------------------------------------- */

static void log_switch(void)
{
    const uint32_t *g = s_sw_regs;

    log_printf("cpuclk: %s -> %s%s %u us (lock %u%s), DMA %02x off, I2S off %u us; A %u B %u pclk %u MHz", clock_point_name(s_sw.from), clock_point_name(s_sw.to),
               s_sw.back ? " (did not lock: back)" : "", (unsigned)s_sw.total_us, (unsigned)s_sw.lock_us,
               s_sw.locked ? "" : ", NO LOCK", (unsigned)s_sw.dma_mask, (unsigned)s_sw.dma_off_us,
               (unsigned)(clock_core_hz() / 1000000u), (unsigned)(clock_core_b_hz() / 1000000u),
               (unsigned)(clock_pclk_hz() / 1000000u));
    log_printf("cpuclk: pll %08x %08x %08x mode %08x grf %08x vop %08x point %u", (unsigned)g[0],
               (unsigned)g[1], (unsigned)g[2], (unsigned)g[3], (unsigned)g[27], (unsigned)g[28], (unsigned)g[29]);
    log_printf("cpuclk: sel %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x", (unsigned)g[4],
               (unsigned)g[5], (unsigned)g[6], (unsigned)g[7], (unsigned)g[8], (unsigned)g[9], (unsigned)g[10],
               (unsigned)g[11], (unsigned)g[12], (unsigned)g[13], (unsigned)g[14], (unsigned)g[15], (unsigned)g[16]);
    log_printf("cpuclk: gate %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x", (unsigned)g[17], (unsigned)g[18],
               (unsigned)g[19], (unsigned)g[20], (unsigned)g[21], (unsigned)g[22], (unsigned)g[23], (unsigned)g[24],
               (unsigned)g[25], (unsigned)g[26]);
}

/* The self-test's log lines, once a boot: in the viz overlay (main memory is short), through
 * startup/ap_ovl.c ap_cpuclk_log; cpuclk_poll() asks again until it can be had. */
OVL_TEXT(viz) __attribute__((noinline)) int cpuclk_log_selftest(void)
{
    uint32_t a_hz = clock_point() == CLOCK_POINT_FLAC ? clock_core_hz() : 224000000u;
    uint32_t b_hz = clock_point() == CLOCK_POINT_FLAC ? clock_core_b_hz() : 448000000u;
    uint32_t a_meas = s_st.a_ticks ? (uint32_t)((uint64_t)s_st.a_cyc * 24000u / s_st.a_ticks) : 0u;
    uint32_t b_meas = s_st.b_ticks ? (uint32_t)((uint64_t)s_st.b_cyc * 24000u / s_st.b_ticks) : 0u;

    log_printf("cpuclk: self-test %s%s%s in %u us: A %u.%03u MHz (%d ppm), B %u.%03u MHz (%d ppm), lock lost %u/%u",
               s_st.stage ? "FAILED at " : "passed", s_st.stage ? k_stage[s_st.stage < ST_N ? s_st.stage : 0] : "",
               s_st.stage ? "" : "", (unsigned)s_st.us, (unsigned)(a_meas / 1000u), (unsigned)(a_meas % 1000u),
               (int)ppm(s_st.a_cyc, s_st.a_ticks, a_hz), (unsigned)(b_meas / 1000u), (unsigned)(b_meas % 1000u),
               (int)ppm(s_st.b_cyc, s_st.b_ticks, b_hz), (unsigned)s_st.unlock, (unsigned)s_st.b_unlock);
    log_printf("cpuclk: self-test kernel %08x/%08x (want %08x), march A %x, B high %x (%u KiB), B low %x, "
               "code A %08x/%08x B %08x/%08x", (unsigned)s_st.a_sig, (unsigned)s_st.b_sig, (unsigned)ST_KERNEL_SIG,
               (unsigned)s_st.a_march, (unsigned)s_st.b_high, (unsigned)s_st.b_high_kib, (unsigned)s_st.b_low,
               (unsigned)s_st.a_code, (unsigned)s_a_code_ref, (unsigned)s_st.b_code, (unsigned)s_b_code_ref);
    log_printf("cpuclk: self-test core B: st_b_state %u (0 never started, 1 running, 2 done), state %u, cmd %u, "
               "hold %u rel %u%s", (unsigned)s_st.b_st, (unsigned)s_st.b_as, (unsigned)s_st.b_cmd,
               (unsigned)s_st.b_hold, (unsigned)s_st.b_rel,
               s_st.stage ? " (the switch's register lines are the FLAC point's)" : "");
    if (s_st.stage)
        log_printf("cpuclk: failed at %u: back at the UI point (96 MHz), off for this build", s_st.stage);
    return 0;
}

/* ---- a program's clock (sdk API 6, services/programs.c a_fast) ----------------------------------
 * Core A at the FLAC point (224 MHz) while a program runs, back at the UI point when it ends. Core B
 * is in reset then (more_mem), so the boot's first switch runs core A's half of the self-test only:
 * its clock, the kernel, March C- over its LOW RAM window (each piece saved and put back: it holds the
 * program's code), its resident code against the sum taken at the UI point, and the PLL's lock. The
 * same record as the tracks' (bootcrumb): "in flight" on the eMMC before the switch, so a boot that
 * dies in it keeps the point off for this build (cpuclk_boot), and a failure does too. The boot
 * gating (clock_periph_init) runs first when no track has had it this boot. Not cpu_b=: the program
 * asks. In the prg overlay: no resident code. 0, or < 0 (the reason is logged). */
static int s_prg_tested;                   /* this boot: the program path's own test passed */

OVL_TEXT(prg) int cpuclk_program(int on)
{
    extern const uint32_t _data_load_start[];
    static volatile uint32_t ten = 10u;
    uint32_t buf[64], unlock = 0;
    unsigned stage = ST_OK;
    int r, test;

    if (!on) {
        if (clock_point() != CLOCK_POINT_UI) {
            clock_set_point(CLOCK_POINT_UI, 0, &s_sw);
            sw_record();
            clock_timer_close();
            backlight_retime();
            watchdog_retime();
            s_retime = 0;
            log_switch();
            s_sw_logged = s_sw_seq;
        }
        return 0;
    }
    if (clock_point() == CLOCK_POINT_FLAC)
        return 0;
    if (s_failed || !bootcrumb_ok() || !watchdog_running() || (DMA_CHEN & (1u << I2S_DMA_CH))) {
        log_printf("cpuclk: program: no 224 MHz: %s", s_failed ? "an earlier failure (off for this build)"
                   : !bootcrumb_ok() ? "no boot trail" : !watchdog_running() ? "the watchdog is not running"
                   : "the audio DMA runs");
        return -1;
    }
    if (!s_periph) {                         /* the boot gating (cpuclk_prepare, the tracks' path) */
        s_periph = 1;
        if (bootcrumb_hp_set(s_rec, REC_PERIPH) != 0) {
            log_printf("cpuclk: program: the gating's record could not be written");
            return -1;
        }
        panel_io_sync();
        r = clock_periph_init();
        g_clk_trace = CLOCK_TRACE_PERIPH | 0xFF01u;
        log_flush(NULL);
        g_clk_trace = CLOCK_TRACE_PERIPH | 0xFF02u;
        clock_periph_log(periph_pr);
        g_clk_trace = CLOCK_TRACE_PERIPH | 0xFF03u;
        if (r < 0) {
            s_failed = ST_PERIPH;
            s_rec = rec_make(ST_PERIPH, rec_passed(s_rec), rec_tried(s_rec));
        }
        if (bootcrumb_hp_set(s_rec, 0) != 0)
            log_printf("cpuclk: the record could not be written");
        g_clk_trace = 0;
        if (s_failed) {
            log_printf("cpuclk: failed at %u (%s): off for this build", ST_PERIPH, k_stage[ST_PERIPH]);
            return -2;
        }
    }
    /* I2S1 on the ACODEC PLL, as dac_cs43131.c's bring-up puts it (CLKSEL3 [15]): a track's first
       play has done that before its switch, a program has not (device 2026-11-27: "gate 16 would be
       too fast"). Its DMA is off (above); sound_open's dac_init sets the whole field again. */
    *(volatile uint32_t *)(0x40180000u + 0x20u) = 0x80008000u;
    if ((r = clock_periph_check(1344000000u)) >= 0) {
        log_printf("cpuclk: program: no 224 MHz: the clock of SDK gate %d would be too fast", r);
        return -3;
    }
    test = !s_prg_tested && !s_admitted;
    if (test) {                              /* in flight: a boot that ends in here keeps it off */
        s_a_code_words = (uint32_t)(_data_load_start - (const uint32_t *)0x03050000u);
        s_a_code_ref = st_sum((const volatile uint32_t *)0x03050000u, s_a_code_words);
        s_rec = rec_make(0, rec_passed(s_rec), rec_tried(s_rec) + 1u);
        if (bootcrumb_hp_set(s_rec, REC_ARMED) != 0) {
            log_printf("cpuclk: program: the record could not be written");
            return -1;
        }
        log_flush(NULL);
    }
    g_clk_trace = CLOCK_TRACE_SWITCH | 1u;
    clock_hold_begin();
    r = clock_set_point(CLOCK_POINT_FLAC, 0, &s_sw);
    g_clk_trace = CLOCK_TRACE_SWITCH | 2u;
    sw_record();
    if (r != CLOCK_SW_OK) {
        stage = ST_LOCK;
    } else if (test) {
        uint32_t t_start = clock_timer_now();

        g_clk_trace = CLOCK_TRACE_SWITCH | 3u;

        unlock += !lock_ok();
        measure_a(&s_st.a_cyc, &s_st.a_ticks);
        unlock += !lock_ok();
        s_st.a_sig = st_kernel(ST_KERNEL_SEED, ST_KERNEL_ITERS, buf, &ten);
        unlock += !lock_ok();
        s_st.a_march = st_march2_keep((volatile uint32_t *)ST_LOW_A, ST_LOW_BYTES / 4u, buf);
        unlock += !lock_ok();
        s_st.a_code = st_sum((const volatile uint32_t *)0x03050000u, s_a_code_words);
        unlock += !lock_ok();
        s_st.us = clock_timer_ticks(t_start, clock_timer_now()) / 24u;
        if (!freq_ok(s_st.a_cyc, s_st.a_ticks, clock_core_hz()))
            stage = ST_A_FREQ;
        else if (unlock || !lock_ok())
            stage = ST_UNLOCK;
        else if (s_st.a_sig != ST_KERNEL_SIG)
            stage = ST_A_KERNEL;
        else if (s_st.a_march)
            stage = ST_A_MARCH;
        else if (s_st.a_code != s_a_code_ref)
            stage = ST_A_CODE;
        if (stage != ST_OK) {
            clock_set_point(CLOCK_POINT_UI, 0, &s_sw);
            sw_record();
        }
    }
    g_clk_trace = CLOCK_TRACE_SWITCH | 4u;
    clock_hold_end();
    clock_timer_close();
    backlight_retime();
    watchdog_retime();
    s_retime = 0;
    g_clk_trace = CLOCK_TRACE_SWITCH | 5u;
    log_switch();
    s_sw_logged = s_sw_seq;
    if (test) {
        uint32_t a_meas = s_st.a_ticks ? (uint32_t)((uint64_t)s_st.a_cyc * 24000u / s_st.a_ticks) : 0u;

        if (stage == ST_OK) {
            s_prg_tested = 1;
            s_rec = rec_make(0, rec_passed(s_rec) + 1u, rec_tried(s_rec));
        } else {
            s_failed = stage;
            s_rec = rec_make(stage, rec_passed(s_rec), rec_tried(s_rec));
        }
        if (bootcrumb_hp_set(s_rec, 0) != 0)
            log_printf("cpuclk: the record could not be written");
        log_printf("cpuclk: program self-test (core A) %s%s in %u us: A %u.%03u MHz, kernel %08x (want %08x), "
                   "march %x, code %08x/%08x, lock lost %u", stage ? "FAILED at " : "passed",
                   stage ? k_stage[stage < ST_N ? stage : 0] : "", (unsigned)s_st.us, (unsigned)(a_meas / 1000u),
                   (unsigned)(a_meas % 1000u), (unsigned)s_st.a_sig, (unsigned)ST_KERNEL_SIG,
                   (unsigned)s_st.a_march, (unsigned)s_st.a_code, (unsigned)s_a_code_ref, (unsigned)unlock);
    } else if (stage != ST_OK) {
        s_failed = stage;
        s_rec = rec_make(stage, rec_passed(s_rec), rec_tried(s_rec));
        if (bootcrumb_hp_set(s_rec, 0) != 0)
            log_printf("cpuclk: the record could not be written");
    }
    g_clk_trace = 0;
    if (stage != ST_OK) {
        log_printf("cpuclk: failed at %u: back at the UI point (96 MHz), off for this build", stage);
        return -4;
    }
    return 0;
}

int ap_cpuclk_log(void);

void cpuclk_poll(void)
{
    uint32_t seq = s_sw_seq;

    if (s_st.done && ap_cpuclk_log() == 0)   /* (startup/ap_ovl.c: < 0 while the overlay can't be had) */
        s_st.done = 0;
    if (seq != s_sw_logged) {
        s_sw_logged = seq;
        log_switch();
    }
    if (s_deny_seq != s_deny_logged) {
        s_deny_logged = s_deny_seq;
        log_printf("cpuclk: FLAC point refused: %s%s", k_why[s_deny_why < 7u ? s_deny_why : 0],
                   s_deny_why == 5u ? (s_deny_gate == 16 ? " (I2S1)" : s_deny_gate == 29 ? " (UART1)" : " (see the gate id)") : "");
        if (s_deny_why == 5u)
            log_printf("cpuclk: the clock of SDK gate %d", s_deny_gate);
    }
    if (s_off_boot && s_armed) {               /* no switch will come this boot: nothing in flight (the
                                                * next boot would take the record for a boot that died) */
        s_armed = 0;
        if (bootcrumb_hp_set(s_rec, 0) != 0)
            log_printf("cpuclk: the record could not be written");
    }
    if (s_retime) {                            /* pclk's users that are not re-timed in the switch */
        s_retime = 0;
        backlight_retime();
        watchdog_retime();
    }
    if (s_persist) {
        int p = s_persist;

        s_persist = 0;
        if (p == 1)
            s_rec = rec_make(0, rec_passed(s_rec) + 1u, rec_tried(s_rec));
        else
            s_rec = rec_make(s_failed, rec_passed(s_rec), rec_tried(s_rec));
        if (bootcrumb_hp_set(s_rec, 0) != 0)
            log_printf("cpuclk: the record could not be written");
        if (p == 2 && s_st.stage == ST_OK)
            log_printf("cpuclk: failed at %u (%s): back at the UI point, off for this build", s_failed,
                       k_stage[s_failed < ST_N ? s_failed : 0]);
    }
}
