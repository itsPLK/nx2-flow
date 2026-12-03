// SPDX-License-Identifier: GPL-2.0-or-later

// What ended a game started through LayeredFS, by the console's own error reports (included by lfs_run.c only).
//
// A game started in a title's place runs with nothing of nx2-flow's watching it: on a Switch 2 a fault ends the program at once,
// and kaiHEN's log is off unless asked for. But the system writes a report of every program it closes for an error (the error
// code, the registers, the callers, the modules), and the reports' service (erpt:r) lets a program read them: the game loader's
// erpt.c does so for its own runs. So the start leaves a mark, RUN_MARK, with the time it began; the menu's next start, finding it,
// asks for the reports written since then, and puts them in the game's folder:
//   <folder>/crash.txt          each report in words (every field the report has), with the run's layered-log.txt after them;
//                               the game's options show it ("View crash log")
//   <folder>/reports/NN.bin     each report as the system wrote it (MessagePack), for a tool to read again
// and says in the game's layered-log.txt how many there were. Nothing of the system's is changed or removed: they are only read.
// With no report in that time, the game was closed from the HOME menu, or the console turned off, or it ended with no report:
// that is said in the log, and no crash.txt is written (an old one is left as it was).

#include <stdarg.h>
#include <time.h>

#define RUN_MARK "sdmc:/nx2-flow/layered-running.txt"
#define RUN_REPORTS_MAX 8               // (the newest, written since the run began)
#define RUN_REPORT_BYTES (256u << 10)   // (a report's whole size, at most: a crash report is some KB)

// The mark of a run that begins: written as the system is asked to start the donor (lfs_launch), read at the next start.
static void run_mark(const LfsGame *g, u64 donor) {
    FILE *f = fopen(RUN_MARK, "w");
    if (!f) return;
    fprintf(f, "%lld\n%016llx\n%016llx\n%s\n%s\n", (long long)time(NULL), (unsigned long long)g->title, (unsigned long long)donor, g->data,
            g->name ? g->name : "");
    fclose(f);
}

// ---- MessagePack, as the reports are written: a map of each field's name and its value, in words
typedef struct {
    const u8 *p;
    size_t at, size;
    FILE *out;
    int quiet;  // (a value read past, not written: one of a field left out, private_field)
} Pack;

static void pk_say(Pack *k, const char *fmt, ...) {
    if (k->quiet) return;
    va_list a;
    va_start(a, fmt);
    vfprintf(k->out, fmt, a);
    va_end(a);
}

// The fields of a report that tell whose console it is, or where it is, or hold what the system keeps secret: left out of
// crash.txt, which is made to be sent with a report (reports/NN.bin keeps them, as the system wrote them, on the card only).
// By a part of the field's name: its serial numbers and lot numbers, game card's ids, the network's addresses and names, the
// TV's identity (EDID, maker's serial), the user's and the console's ids, and the encrypted parts (of no use read here).
static int private_field(const u8 *name, size_t n) {
    static const char *const parts[] = {"Serial", "LotNumber", "GameCardCID", "GameCardDeviceId", "IPAddress", "SubnetMask", "Gateway",
                                        "DNS", "Proxy", "MacAddress", "SSID", "AccessPoint", "NetworkProfile", "Edid", "Monitor",
                                        "DeviceId", "UserId", "Account", "Nickname", "Nsa", "Encrypt", "DyingMessage", "Region",
                                        "Timezone", "TimeZone", "Language", "PhysicalAddress", "ReportIdentifier", "Identifier"};
    char s[96];
    if (n >= sizeof s) n = sizeof s - 1;
    memcpy(s, name, n), s[n] = 0;
    for (unsigned i = 0; i < sizeof parts / sizeof *parts; i++)
        if (strstr(s, parts[i])) return 1;
    return 0;
}

static int pk_need(Pack *k, size_t n) { return k->at + n <= k->size; }
static u64 pk_be(Pack *k, int n) {
    u64 v = 0;
    for (int i = 0; i < n; i++) v = v << 8 | k->p[k->at + i];
    k->at += n;
    return v;
}

static int pk_value(Pack *k, int depth);

// A string or a blob of `n` bytes: a string as it is (when it is text), else its bytes in hex (the first 512)
static int pk_bytes(Pack *k, size_t n, int text) {
    if (!pk_need(k, n)) return -1;
    const u8 *b = k->p + k->at;
    int printable = text;
    for (size_t i = 0; i < n && printable; i++) printable = b[i] >= 0x20 && b[i] < 0x7F;
    if (printable) {
        pk_say(k, "\"%.*s\"", (int)n, (const char *)b);
    } else {
        // (8 bytes in a row: often a 64-bit number of the program, as the system keeps it; else plain hex)
        if (n == 8) {
            u64 v;
            memcpy(&v, b, 8);
            pk_say(k, "0x%016llx", (unsigned long long)v);
        } else {
            const size_t show = n < 512 ? n : 512;
            for (size_t i = 0; i < show; i++) pk_say(k, "%s%02x", i && !(i % 32) ? "\n      " : "", b[i]);
            if (show < n) pk_say(k, " ... (%zu bytes)", n);
        }
    }
    k->at += n;
    return 0;
}

static int pk_list(Pack *k, u32 n, int depth) {
    pk_say(k, "[");
    for (u32 i = 0; i < n; i++) {
        if (i) pk_say(k, i % 8 ? ", " : ",\n      ");
        if (pk_value(k, depth + 1) < 0) return -1;
    }
    pk_say(k, "]");
    return 0;
}

static int pk_map(Pack *k, u32 n, int depth) {
    for (u32 i = 0; i < n; i++) {
        // (a field's name, a short string: told before its value is written, to leave out a private one)
        int hide = 0;
        if (pk_need(k, 1)) {
            const u8 t = k->p[k->at];
            const size_t len = (t & 0xE0) == 0xA0 ? (size_t)(t & 31) : t == 0xD9 && pk_need(k, 2) ? k->p[k->at + 1] : 0;
            const size_t from = k->at + ((t & 0xE0) == 0xA0 ? 1 : 2);
            hide = !k->quiet && len && from + len <= k->size && private_field(k->p + from, len);
        }
        pk_say(k, depth ? "\n    %*s" : "  ", depth * 2, "");
        if (pk_value(k, depth + 1) < 0) return -1;  // (its name)
        pk_say(k, ": ");
        if (hide) pk_say(k, "(left out: it identifies the console or its network)"), k->quiet = 1;
        const int r = pk_value(k, depth + 1);
        if (hide) k->quiet = 0;
        if (r < 0) return -1;
        if (!depth) pk_say(k, "\n");
    }
    return 0;
}

static int pk_value(Pack *k, int depth) {
    if (depth > 16 || !pk_need(k, 1)) return -1;
    const u8 t = k->p[k->at++];
    if (t <= 0x7F) return pk_say(k, "%u", t), 0;
    if (t >= 0xE0) return pk_say(k, "%d", (int)(s8)t), 0;
    if ((t & 0xF0) == 0x80) return pk_map(k, t & 15, depth);
    if ((t & 0xF0) == 0x90) return pk_list(k, t & 15, depth);
    if ((t & 0xE0) == 0xA0) return pk_bytes(k, t & 31, 1);
    switch (t) {
    case 0xC0: return pk_say(k, "nil"), 0;
    case 0xC2: return pk_say(k, "false"), 0;
    case 0xC3: return pk_say(k, "true"), 0;
    case 0xC4: case 0xC5: case 0xC6: {
        const int w = t == 0xC4 ? 1 : t == 0xC5 ? 2 : 4;
        if (!pk_need(k, w)) return -1;
        return pk_bytes(k, (size_t)pk_be(k, w), 0);
    }
    case 0xD9: case 0xDA: case 0xDB: {
        const int w = t == 0xD9 ? 1 : t == 0xDA ? 2 : 4;
        if (!pk_need(k, w)) return -1;
        return pk_bytes(k, (size_t)pk_be(k, w), 1);
    }
    case 0xCC: case 0xCD: case 0xCE: case 0xCF: {
        const int w = 1 << (t - 0xCC);
        if (!pk_need(k, w)) return -1;
        const u64 v = pk_be(k, w);
        return pk_say(k, w >= 4 && v > 0xFFFF ? "0x%llx" : "%llu", (unsigned long long)v), 0;
    }
    case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        const int w = 1 << (t - 0xD0);
        if (!pk_need(k, w)) return -1;
        u64 v = pk_be(k, w);
        if (w < 8 && (v >> (w * 8 - 1) & 1)) v |= ~0ull << (w * 8);  // (its sign)
        return pk_say(k, "%lld", (long long)v), 0;
    }
    case 0xDC: case 0xDD: {
        const int w = t == 0xDC ? 2 : 4;
        if (!pk_need(k, w)) return -1;
        return pk_list(k, (u32)pk_be(k, w), depth);
    }
    case 0xDE: case 0xDF: {
        const int w = t == 0xDE ? 2 : 4;
        if (!pk_need(k, w)) return -1;
        return pk_map(k, (u32)pk_be(k, w), depth);
    }
    default:
        return pk_say(k, "(a value of kind %02x this doesn't read)", t), -1;
    }
}

// The error code a report has (its field ErrorCode), into `code`: "" when it has none
static void report_code(const u8 *r, size_t n, char *code, size_t size) {
    code[0] = 0;
    for (size_t at = 0; at + 11 < n; at++) {
        if (memcmp(r + at, "ErrorCode", 9) || (r[at + 9] & 0xE0) != 0xA0) continue;
        const size_t len = r[at + 9] & 31;
        if (at + 10 + len > n) break;
        snprintf(code, size, "%.*s", (int)len, (const char *)r + at + 10);
        return;
    }
}

static const char *code_words(const char *code) {
    return !strcmp(code, "2168-0000") ? "an instruction the processor doesn't know"
         : !strcmp(code, "2168-0001") ? "a jump to a place with no code (instruction abort)"
         : !strcmp(code, "2168-0002") ? "memory read or written where there is none (data abort)"
         : !strcmp(code, "2168-0003") ? "a misaligned access"
         : !strcmp(code, "2168-0006") ? "the program ended itself (a break: an abort of the game's SDK, often a failed check)"
         : !strcmp(code, "2168-0008") ? "a system call the kernel didn't allow"
         : !strncmp(code, "2168-", 5) ? "a fault of the program"
         // (the file system's results the game's SDK aborts on: 6400-6449 are its "permission denied". Through LayeredFS the
         // game has the title's permissions, not its own: a kind of save or storage the title doesn't have, often a device save)
         : !strncmp(code, "2002-64", 7) ? "the file system refused the game something it isn't permitted (it has the title's permissions: "
                                          "often a kind of save the title doesn't have, such as a device save)"
         : !strncmp(code, "2002-", 5) ? "a file system error the game's SDK stopped on"
         : "";
}

// ---- the run before: its mark, the reports since it began, the files they go to
static void run_reports(void) {
    FILE *m = fopen(RUN_MARK, "r");
    if (!m) return;
    long long began = 0;
    unsigned long long title = 0, donor = 0;
    char data[256] = {0}, name[256] = {0};
    const int got = fscanf(m, "%lld %llx %llx %255[^\n] %255[^\n]", &began, &title, &donor, data, name);
    fclose(m);
    remove(RUN_MARK);  // (read once: a report of a later run is never put in this game's folder)
    if (got < 4 || !began || strncmp(data, "sdmc:/", 6)) return;

    char path[320];
    snprintf(path, sizeof path, "%s/layered-log.txt", data);
    FILE *log = fopen(path, "a");
    if (log) fprintf(log, "\nthe run, as the console recorded it (asked at nx2-flow's next start):\n");

    Service r, mgr;
    Result rc = smGetService(&r, "erpt:r");
    if (R_FAILED(rc)) {
        if (log) fprintf(log, "  the console's error reports can't be asked here (erpt:r: %x)\n", rc), fclose(log);
        return;
    }
    rc = serviceDispatch(&r, 1, .out_num_objects = 1, .out_objects = &mgr);
    if (R_FAILED(rc)) {
        if (log) fprintf(log, "  the console's error reports can't be listed (%x)\n", rc), fclose(log);
        serviceClose(&r);
        return;
    }
    // (the list's size is checked by the service: the game loader's erpt.c found which, a Switch's first)
    static u8 list[0x4000];
    static const u32 sizes[] = {0x15E8, 0x15E0, 0x15E4, 0x2000, 0x4000};
    u32 list_size = 0;
    for (unsigned k = 0; k < sizeof sizes / sizeof *sizes && !list_size; k++) {
        const u32 type = 2;  // (any kind)
        memset(list, 0, sizeof list);
        if (R_SUCCEEDED(serviceDispatchIn(&mgr, 0, type, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
                                          .buffers = {{list, sizes[k]}})))
            list_size = sizes[k];
    }
    u32 count = list_size ? *(const u32 *)list : 0;
    if (count > (list_size - 8) / 0x70) count = (list_size - 8) / 0x70;
    if (!list_size && log) fprintf(log, "  the console's list of error reports can't be read\n");

    u8 *buf = malloc(RUN_REPORT_BYTES);
    FILE *crash = NULL;
    int found = 0;
    char folder[300];
    snprintf(folder, sizeof folder, "%s/reports", data);
    for (u32 k = 0; buf && k < count && found < RUN_REPORTS_MAX; k++) {
        const u8 *info = list + 8 + k * 0x70;
        s64 when = 0;  // (when it was written, by the clock the user sets: the newest come first)
        memcpy(&when, info + 0x40, 8);
        if (when < began - 5) break;
        Service rep;
        if (R_FAILED(serviceDispatch(&r, 0, .out_num_objects = 1, .out_objects = &rep))) break;
        struct {
            u8 id[20];
        } in;
        memcpy(in.id, info + 4, 20);
        size_t n = 0;
        if (R_SUCCEEDED(serviceDispatchIn(&rep, 0, in))) {
            while (n < RUN_REPORT_BYTES) {
                u32 part = 0;
                if (R_FAILED(serviceDispatchOut(&rep, 1, part, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
                                                .buffers = {{buf + n, RUN_REPORT_BYTES - n}})) || !part)
                    break;
                n += part;
            }
            serviceDispatch(&rep, 4);
        }
        serviceClose(&rep);
        if (!n) continue;

        if (!found) {  // (the first: the folder's old reports go, the crash file begins)
            mkdir(folder, 0777);
            for (int i = 0; i < RUN_REPORTS_MAX; i++) {
                snprintf(path, sizeof path, "%s/%02d.bin", folder, i);
                remove(path);
            }
            snprintf(path, sizeof path, "%s/crash.txt", data);
            crash = fopen(path, "w");
            if (crash) {
                const u32 hos = hosversionGet();
                char at[32] = "";
                const time_t t = (time_t)began;
                strftime(at, sizeof at, "%Y-%m-%d %H:%M:%S", localtime(&t));
                fprintf(crash, "nx2-flow crash report: a game started through kaiHEN's LayeredFS\n");
                fprintf(crash, "game:     %s (%016llx), in place of %016llx\n", name[0] ? name : "?", title, donor);
                fprintf(crash, "console:  Switch 2, system %u.%u.%u\n", HOSVER_MAJOR(hos), HOSVER_MINOR(hos), HOSVER_MICRO(hos));
                fprintf(crash, "started:  %s (the console's clock)\n", at);
                fprintf(crash, "ended:    the console wrote the error reports below since it started, the newest first.\n");
                fprintf(crash, "          (a report of another program written in that time is here too: its ProgramId says whose)\n");
                fprintf(crash, "\nTo report this, send this file. The reports are as the system wrote them, in words, with the fields that "
                               "identify the console, its network or its user left out.\n<folder>/reports/ has them whole, as the system "
                               "wrote them: those files keep the fields left out here, so don't send them.\n");
            }
        }
        snprintf(path, sizeof path, "%s/%02d.bin", folder, found);
        FILE *raw = fopen(path, "wb");
        if (raw) fwrite(buf, 1, n, raw), fclose(raw);
        char code[32];
        report_code(buf, n, code, sizeof code);
        const char *words = code_words(code);
        if (log) fprintf(log, "  a report written %llds after the start: %s%s%s\n", (long long)(when - began), code[0] ? code : "(no code)",
                         words[0] ? ", " : "", words);
        if (crash) {
            fprintf(crash, "\n================================================================================\n");
            fprintf(crash, "report %d: written %llds after the start; error %s%s%s (%zu bytes)\n", found, (long long)(when - began),
                    code[0] ? code : "(none)", words[0] ? ": " : "", words, n);
            fprintf(crash, "--------------------------------------------------------------------------------\n");
            Pack p = {buf, 0, n, crash};
            if (pk_value(&p, 0) < 0) fprintf(crash, "\n  (the rest of the report couldn't be read as fields: reports/%02d.bin has it whole)\n", found);
        }
        found++;
    }
    free(buf);
    serviceClose(&mgr);
    serviceClose(&r);

    if (log) {
        if (!found && list_size)
            fprintf(log, "  no error report since it started: it was closed from the HOME menu, or the console turned off, "
                         "or it ended with no report\n");
        else if (found)
            fprintf(log, "  %d report%s: %s/crash.txt has them in words, %s/ as they are\n", found, found == 1 ? "" : "s", data, folder);
        fclose(log);
    }
    if (crash) {
        // (the run's own log after the reports, as the game loader's crash.txt has its log)
        fprintf(crash, "\n================================================================================\nlayered-log.txt:\n");
        snprintf(path, sizeof path, "%s/layered-log.txt", data);
        FILE *in = fopen(path, "rb");
        if (in) {
            static char block[0x1000];
            size_t got_;
            while ((got_ = fread(block, 1, sizeof block, in)) > 0) fwrite(block, 1, got_, crash);
            fclose(in);
        }
        fclose(crash);
    }
}
