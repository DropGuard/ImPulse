/* C ABI for qimgv-engine. Mirrors engine/qimgv-engine-ffi/src/lib.rs.
 *
 * Contract:
 *  - Engine-instance calls come from a single thread (the Qt main thread).
 *    Stateless probe, comparison, PNG metadata and displacement calls are
 *    worker-safe and do not borrow an engine instance.
 *  - No panic ever crosses this boundary; failures return negative/enum codes
 *    and qimgv_last_error() yields a thread-local diagnostic message valid
 *    until the next engine call on the same thread.
 *  - String out-buffers are filled with NUL-terminated UTF-8;
 *    QIMGV_ERR_TRUNCATED signals an undersized buffer. A take_event that
 *    truncates has written nothing and has NOT consumed the event: the engine
 *    holds it and returns it on the next call, so growing the buffer and
 *    retrying is always safe. (export_listing instead answers with the size it
 *    needs and writes nothing until it fits — two different protocols, both
 *    lossless.)
 *  - `notify` is invoked from an engine thread after each event is queued.
 *    It must not call back into the engine and must not touch Qt objects —
 *    its job is to wake the Qt event loop (e.g. write to an eventfd).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct qimgv_engine qimgv_engine;

/* status codes */
#define QIMGV_OK 0
#define QIMGV_ERR_IO 1
#define QIMGV_ERR_ENGINE_GONE 2
#define QIMGV_ERR_INVALID 3
#define QIMGV_ERR_PANIC 4
#define QIMGV_ERR_EMPTY 5
#define QIMGV_ERR_TRUNCATED 6
#define QIMGV_ERR_BAD_SORT 7
#define QIMGV_ERR_BAD_UTF8 8

/* event kinds (qimgv_event.kind) */
#define QIMGV_EVENT_NONE 0
#define QIMGV_EVENT_DIR_LISTED 1
#define QIMGV_EVENT_OPEN_FAILED 2
#define QIMGV_EVENT_DIR_MUTATED 3
/* The rows are the same, their order is not: permute, do not rebuild. */
#define QIMGV_EVENT_SORT_CHANGED 4
/* The folders before and after this one were read: only the export's sibling
 * fields changed. */
#define QIMGV_EVENT_SIBLINGS_LISTED 5

/* export_listing's opened_as: what the open named */
#define QIMGV_OPENED_DIR 0
#define QIMGV_OPENED_FILE 1

/* mutation kinds (qimgv_mutation.kind) */
#define QIMGV_MUT_ADDED 1
#define QIMGV_MUT_MODIFIED 2
#define QIMGV_MUT_REMOVED 3
/* One entry, a new path: subject_buf is where it is now and old_buf is the
 * path it had. The only kind with a second subject. */
#define QIMGV_MUT_RENAMED 4

/* image formats (qimgv_probe_result.format) */
#define QIMGV_FMT_UNKNOWN 0
#define QIMGV_FMT_JPEG 1
#define QIMGV_FMT_PNG 2
#define QIMGV_FMT_GIF 3
#define QIMGV_FMT_WEBP 4
#define QIMGV_FMT_AVIF 5
#define QIMGV_FMT_JXL 6
#define QIMGV_FMT_BMP 7
#define QIMGV_FMT_TIFF 8

/* sort modes (maps qimgv's SortingMode; bridge maps explicitly) */
#define QIMGV_SORT_NAME 0
#define QIMGV_SORT_NAME_DESC 1
#define QIMGV_SORT_TIME 2
#define QIMGV_SORT_TIME_DESC 3
#define QIMGV_SORT_SIZE 4
#define QIMGV_SORT_SIZE_DESC 5

typedef struct qimgv_entry_meta {
    uint64_t size;
    int64_t mtime_ms; /* ms since Unix epoch */
    int is_dir;
    int has_metadata; /* 1 when size/mtime are available; 0 when deferred */
} qimgv_entry_meta;

typedef struct qimgv_event {
    int kind;       /* QIMGV_EVENT_* */
    int code;       /* QIMGV_ERR_* (QIMGV_OK for DIR_LISTED) */
    uint64_t epoch; /* session returned by open_dir */
    /* For DIR_MUTATED: the engine's ordinal of this mutation, assigned before
     * the event could be dropped downstream. 0 for the other kinds. Nothing
     * compares it — a listing does not have to be the same size at the same
     * number — so it is a log key, not a version: it lets a line printed by the
     * engine and a line printed by the consumer be matched by someone reading
     * both, which is the difference between "the mirror did not apply it" and
     * "the engine never emitted it". Set QIMGV_ENGINE_TRACE=1 to get both. */
    uint64_t seq;
    /* Diagnostic version at emission. A mirror uses the exported snapshot's
     * version instead: a pull can already include more than this notice. */
    uint64_t revision;
} qimgv_event;

typedef struct qimgv_listing_times {
    uint64_t scan_ms;
    uint64_t metadata_ms; /* included in scan_ms when QIMGV_DIR_TRACE=1 */
    uint64_t install_ms;
    uint64_t queue_ms; /* publication to notice read */
} qimgv_listing_times;

typedef struct qimgv_mutation {
    int32_t kind; /* QIMGV_MUT_* */
    int32_t is_dir;
    uint64_t size;
    int64_t mtime_ms;
    /* The entry's position in the engine's own order at the time of the
     * event: where an Added entry was inserted, where a Modified entry sits
     * after its metadata re-sort, where a Removed entry lived. For diagnostics
     * only; it does not index the mirror or a later snapshot. */
    int32_t index;
} qimgv_mutation;

typedef struct qimgv_probe_result {
    int32_t format;      /* QIMGV_FMT_* */
    int32_t animated;    /* 0/1 */
    int32_t orientation; /* EXIF 1..=8; 1 = normal/unknown */
    int32_t width;       /* 0 = unknown */
    int32_t height;
} qimgv_probe_result;

typedef struct qimgv_png_decode_result {
    uint32_t width;
    uint32_t height;
    uint32_t dots_per_meter_x;
    uint32_t dots_per_meter_y;
    int32_t srgb;
    int32_t has_alpha;
    int32_t indexed;
    uint8_t *palette;
    size_t palette_len;
    uint8_t *transparency;
    size_t transparency_len;
    uint8_t *icc_profile;
    size_t icc_profile_len;
} qimgv_png_decode_result;

typedef void (*qimgv_notify_fn)(void *user);
/* Process-lifetime callback, callable concurrently on any thread, including
 * during a Rust panic. Must not throw or call back into the engine. Target and
 * message are UTF-8 byte spans borrowed only for this call, without a trailing
 * NUL. Levels are 1=error, 2=warn, 3=info, 4=debug, 5=trace. */
typedef void (*QimgvLogSink)(uint8_t level, const uint8_t *target, size_t target_len, const uint8_t *message,
                             size_t message_len);
/* PNG metadata callback. key/value are borrowed byte spans valid only during
 * the callback; they are not NUL terminated. Malformed chunks are skipped. */
typedef void (*qimgv_png_text_fn)(void *user, const uint8_t *key, size_t key_len, const uint8_t *value,
                                  size_t value_len);

/* Compile-time layout pinning. These five structs cross by value, so their
 * layout IS the ABI — and unlike a symbol name, a layout mismatch does not fail
 * at link time: the call resolves, the arguments are simply read from the wrong
 * bytes. The same numbers are asserted on the Rust side
 * (engine/qimgv-engine-ffi/src/lib.rs, "ABI layout pins") and
 * tests/architecture_rules.py R5 fails if the two literals disagree.
 *
 * They live here rather than in a test file because the production build must
 * check them too: whoever includes this header compiles the contract. */
#ifdef __cplusplus
#define QIMGV_PIN(what, cond) static_assert(cond, what " layout drift")
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define QIMGV_PIN(what, cond) _Static_assert(cond, what " layout drift")
#else
#define QIMGV_PIN(what, cond) /* no compile-time assert available */
#endif

QIMGV_PIN("qimgv_png_decode_result", sizeof(qimgv_png_decode_result) == 80);
QIMGV_PIN("qimgv_png_decode_result.width", offsetof(qimgv_png_decode_result, width) == 0);
QIMGV_PIN("qimgv_png_decode_result.height", offsetof(qimgv_png_decode_result, height) == 4);
QIMGV_PIN("qimgv_png_decode_result.dots_per_meter_x", offsetof(qimgv_png_decode_result, dots_per_meter_x) == 8);
QIMGV_PIN("qimgv_png_decode_result.dots_per_meter_y", offsetof(qimgv_png_decode_result, dots_per_meter_y) == 12);
QIMGV_PIN("qimgv_png_decode_result.srgb", offsetof(qimgv_png_decode_result, srgb) == 16);
QIMGV_PIN("qimgv_png_decode_result.has_alpha", offsetof(qimgv_png_decode_result, has_alpha) == 20);
QIMGV_PIN("qimgv_png_decode_result.indexed", offsetof(qimgv_png_decode_result, indexed) == 24);
QIMGV_PIN("qimgv_png_decode_result.palette", offsetof(qimgv_png_decode_result, palette) == 32);
QIMGV_PIN("qimgv_png_decode_result.palette_len", offsetof(qimgv_png_decode_result, palette_len) == 40);
QIMGV_PIN("qimgv_png_decode_result.transparency", offsetof(qimgv_png_decode_result, transparency) == 48);
QIMGV_PIN("qimgv_png_decode_result.transparency_len", offsetof(qimgv_png_decode_result, transparency_len) == 56);
QIMGV_PIN("qimgv_png_decode_result.icc_profile", offsetof(qimgv_png_decode_result, icc_profile) == 64);
QIMGV_PIN("qimgv_png_decode_result.icc_profile_len", offsetof(qimgv_png_decode_result, icc_profile_len) == 72);

/* (u64,i64,int) */
QIMGV_PIN("qimgv_entry_meta", sizeof(qimgv_entry_meta) == 24);
QIMGV_PIN("qimgv_entry_meta.size", offsetof(qimgv_entry_meta, size) == 0);
QIMGV_PIN("qimgv_entry_meta.mtime_ms", offsetof(qimgv_entry_meta, mtime_ms) == 8);
QIMGV_PIN("qimgv_entry_meta.is_dir", offsetof(qimgv_entry_meta, is_dir) == 16);
QIMGV_PIN("qimgv_entry_meta.has_metadata", offsetof(qimgv_entry_meta, has_metadata) == 20);

/* (int,int,u64,u64,u64) */
QIMGV_PIN("qimgv_event", sizeof(qimgv_event) == 32);
QIMGV_PIN("qimgv_event.kind", offsetof(qimgv_event, kind) == 0);
QIMGV_PIN("qimgv_event.code", offsetof(qimgv_event, code) == 4);
QIMGV_PIN("qimgv_event.epoch", offsetof(qimgv_event, epoch) == 8);
QIMGV_PIN("qimgv_event.seq", offsetof(qimgv_event, seq) == 16);
QIMGV_PIN("qimgv_event.revision", offsetof(qimgv_event, revision) == 24);

QIMGV_PIN("qimgv_listing_times", sizeof(qimgv_listing_times) == 32);
QIMGV_PIN("qimgv_listing_times.scan_ms", offsetof(qimgv_listing_times, scan_ms) == 0);
QIMGV_PIN("qimgv_listing_times.metadata_ms", offsetof(qimgv_listing_times, metadata_ms) == 8);
QIMGV_PIN("qimgv_listing_times.install_ms", offsetof(qimgv_listing_times, install_ms) == 16);
QIMGV_PIN("qimgv_listing_times.queue_ms", offsetof(qimgv_listing_times, queue_ms) == 24);

/* (int32,int32,u64,int64,int32) — index packs at 24, size pads to 32 */
QIMGV_PIN("qimgv_mutation", sizeof(qimgv_mutation) == 32);
QIMGV_PIN("qimgv_mutation.kind", offsetof(qimgv_mutation, kind) == 0);
QIMGV_PIN("qimgv_mutation.is_dir", offsetof(qimgv_mutation, is_dir) == 4);
QIMGV_PIN("qimgv_mutation.size", offsetof(qimgv_mutation, size) == 8);
QIMGV_PIN("qimgv_mutation.mtime_ms", offsetof(qimgv_mutation, mtime_ms) == 16);
QIMGV_PIN("qimgv_mutation.index", offsetof(qimgv_mutation, index) == 24);

/* 5 x int32 */
QIMGV_PIN("qimgv_probe_result", sizeof(qimgv_probe_result) == 20);
QIMGV_PIN("qimgv_probe_result.format", offsetof(qimgv_probe_result, format) == 0);
QIMGV_PIN("qimgv_probe_result.animated", offsetof(qimgv_probe_result, animated) == 4);
QIMGV_PIN("qimgv_probe_result.orientation", offsetof(qimgv_probe_result, orientation) == 8);
QIMGV_PIN("qimgv_probe_result.width", offsetof(qimgv_probe_result, width) == 12);
QIMGV_PIN("qimgv_probe_result.height", offsetof(qimgv_probe_result, height) == 16);

/* The engine crate version, static. */
const char *qimgv_engine_version(void);
const char *qimgv_last_error(void);

/* Call before engine creation. Returns 1 on installing the process logger and
 * chaining the Rust panic hook, 0 for NULL, an existing logger or failure. */
int32_t qimgv_engine_install_log_sink(QimgvLogSink sink);

/* `formats_extensions_utf8`: '\n'-joined extension whitelist ("jpg\npng") or
 * NULL to accept everything. Sourced from Settings::supportedFormats(). */
qimgv_engine *qimgv_engine_new(qimgv_notify_fn notify, void *user, const char *formats_extensions_utf8);
/* Same lifetime and arguments. Name-ordered listings can defer regular file
 * attributes. For entry_at, has_metadata reports whether size and mtime_ms are
 * available; export_listing rows carry the same explicit flag. QIMGV_UNKNOWN_SIZE
 * is the wire sentinel written into size when metadata is unavailable.
 * Size/time orders are complete. */
#define QIMGV_UNKNOWN_SIZE UINT64_MAX
qimgv_engine *qimgv_engine_new_for_navigation(qimgv_notify_fn notify, void *user, const char *formats_extensions_utf8);
/* Destroys the engine; NULL tolerated. Panics are contained (see qimgv_last_error). */
void qimgv_engine_free(qimgv_engine *engine);

/* Commands — return QIMGV_OK when accepted (asynchronous; results arrive as
 * events). */
/* sort_mode: QIMGV_SORT_* applied atomically with the scan, or -1 to keep
 * the engine's most recently requested sort. */
/* epoch_out (nullable) receives the session id for this open; events with a
 * smaller epoch belong to older sessions and should be dropped. */
/* target_utf8: a folder, or a file whose folder is opened with the file named
 * (export: opened_as QIMGV_OPENED_FILE). The engine decides which; a target
 * that is neither answers QIMGV_EVENT_OPEN_FAILED. The named file is listed
 * when its extension is on the whitelist or its head is an image, even while
 * hidden. */
int qimgv_engine_open(qimgv_engine *engine, const char *target_utf8, int sort_mode, uint64_t *epoch_out);

/* 1 when the engine watches directories itself (Linux and Windows) and DIR_MUTATED
 * events will fire; 0 means the caller keeps its platform watcher. */
int qimgv_engine_supports_watching(void);
int qimgv_engine_stop_watch(qimgv_engine *engine);
/* Re-sorts by QIMGV_SORT_*; bad mode = QIMGV_ERR_BAD_SORT. */
int qimgv_engine_set_sort(qimgv_engine *engine, int mode);
/* Nonzero = show hidden; rescans when it changes anything. */
int qimgv_engine_set_show_hidden(qimgv_engine *engine, int show);

/* State reads — synchronous. count() returns -1 on error. */
int qimgv_engine_file_count(qimgv_engine *engine);
/* Current directory count, -1 on null engine or panic. */
int qimgv_engine_dir_count(qimgv_engine *engine);
/* Entry index (0-based): fills out, copies name/path NUL-terminated (QIMGV_ERR_TRUNCATED if a buffer is too small); out of range = QIMGV_ERR_EMPTY. */
int qimgv_engine_file_entry_at(qimgv_engine *engine, int index, qimgv_entry_meta *out, char *name_buf, size_t name_cap,
                               char *path_buf, size_t path_cap);
/* Directory entry index; same contract as qimgv_engine_file_entry_at. */
int qimgv_engine_dir_entry_at(qimgv_engine *engine, int index, qimgv_entry_meta *out, char *name_buf, size_t name_cap,
                              char *path_buf, size_t path_cap);

/* Returns 1 if an event was written, 0 if none pending, otherwise a POSITIVE
 * QIMGV_ERR_* code — so a caller must compare against 1, not against 0: any
 * other value than those two wrote NOTHING, and out/mutation/subject_buf still
 * hold the previous event. Reading a refusal as "an event arrived" re-applies
 * that stale event.
 *
 * Snapshot consumers pass NULL for subject_buf, old_buf and mutation (zero
 * capacities). This reads only the notice. The latest state is obtained from
 * qimgv_engine_export_listing and is not reconstructed from queued notices.
 *
 * Diagnostic callers can request the payload: subject_buf receives the
 * directory for DIR_LISTED, SORT_CHANGED, SIBLINGS_LISTED or OPEN_FAILED, the full changed
 * path for DIR_MUTATED. For a rename, old_buf receives the previous path.
 * Truncation or an omitted old_buf for a rename leaves the event queued.
 * mutation->index is the position at emission, not a stable row ID. */
int qimgv_engine_take_event(qimgv_engine *engine, qimgv_event *out, char *subject_buf, size_t subject_cap,
                            char *old_buf, size_t old_cap, qimgv_mutation *mutation);

/* Notice-only take_event. If supplied, times must point to separate writable
 * storage. It is written only for a successfully dequeued DIR_LISTED notice. */
int qimgv_engine_take_notice(qimgv_engine *engine, qimgv_event *out, qimgv_listing_times *times);

/* Snapshot export, little-endian. The header is u32 file_count, u32 dir_count,
 * u64 session, u64 revision, i32 applied_sort and u32 directory_len, followed
 * by directory bytes, then u32 opened_as (QIMGV_OPENED_*), u32 named_len and the
 * named bytes (none for a folder), then u32 siblings_known (0/1), u32 prev_len, u32 next_len,
 * prev bytes and next bytes: the folders before and after this one in its
 * parent, empty when there is none or while siblings_known is 0. Each file
 * then directory has u64 id, u64 content_revision,
 * u64 size, i64 mtime_ms, u32 name_len, u32 path_len, name bytes, path bytes.
 * Strings are UTF-8 without a NUL. Header and rows are read under one lock.
 * Call with cap=0 to query needed_out (QIMGV_ERR_TRUNCATED). */
int qimgv_engine_export_listing(qimgv_engine *engine, unsigned char *buf, size_t cap, uint32_t *needed_out,
                                uint32_t *file_count_out, uint32_t *dir_count_out, uint64_t *revision_out);

/* Pure function — thread-safe, does not touch the engine instance. One file
 * open, header-only parse. Parse failures are QIMGV_OK with FMT_UNKNOWN and
 * zero dimensions; only an unreadable file is ERR_IO. */
int qimgv_engine_probe(const char *path_utf8, qimgv_probe_result *out);
/* Same probe over an already captured byte span; it never opens a path. data
 * is borrowed for this call and must reference len readable bytes. NULL data
 * is accepted only when len is zero. Malformed/unsupported bytes return
 * QIMGV_OK with FMT_UNKNOWN and zero dimensions. */
int qimgv_engine_probe_bytes(const uint8_t *data, size_t len, qimgv_probe_result *out);

/* Stateless, worker-safe. Each non-null buffer must contain exactly width *
 * height * 4 initialized bytes, tightly packed, opaque or premultiplied.
 * The caller lends src for reading and dst for exclusive writing for this
 * call only. Buffers must be disjoint. Use dst only on QIMGV_OK. */
int qimgv_engine_resample(const uint8_t *src, size_t src_len, uint32_t width, uint32_t height, uint8_t *dst,
                          size_t dst_len, uint32_t dst_width, uint32_t dst_height);

/* Stateless, worker-safe in-place unsharp mask. The caller lends a valid,
 * readable and writable span containing exactly width * height * 4 tightly
 * packed bytes for an opaque RGB32 or premultiplied ARGB32 image. The fourth
 * byte is preserved. Invalid input or a failed blur leaves pixels unchanged.
 * Returns QIMGV_OK on success and the same status values as resample otherwise. */
int qimgv_engine_sharpen(uint8_t *pixels, size_t len, uint32_t width, uint32_t height);

/* Walk readable PNG tEXt/zTXt/iTXt chunks through IDAT/IEND. A malformed
 * image is a successful empty result; only an unreadable path returns IO.
 * The callback owns no memory, must not throw/unwind, and returns synchronously. */
int qimgv_png_text_keys(const char *path_utf8, qimgv_png_text_fn callback, void *user);
/* Pixel row layouts selected by output_format. output must provide
 * output_stride * height bytes and output_stride must be at least the row size.
 * BGRA32 writes four bytes per pixel with straight alpha (QImage RGB32/ARGB32
 * layout); GRAY8 writes one sample per pixel; INDEXED8 writes palette indices.
 * A PNG whose decoded color type does not match output_format returns INVALID. */
#define QIMGV_PNG_OUTPUT_BGRA32 0
#define QIMGV_PNG_OUTPUT_GRAY8 1
#define QIMGV_PNG_OUTPUT_INDEXED8 2
/* result is written only on QIMGV_OK; release it with
 * qimgv_png_decode_result_free. */
int qimgv_png_decode_direct(const uint8_t *data, size_t len, uint8_t *output, size_t output_stride, int output_format,
                            qimgv_png_decode_result *result, qimgv_png_text_fn text_callback, void *text_user);
/* Frees every buffer owned by result and zeroes it; NULL is tolerated. */
void qimgv_png_decode_result_free(qimgv_png_decode_result *result);

/* Stateless worker-safe displacement. Use qimgv_file_displace_operation.
 * Backup ignores destination. QIMGV_OK means the callback ran;
 * its code is FileOpResult's stable code (0 success, 2 directory refusal,
 * 5 missing source, 10 platform failure). Borrowed byte spans last only during
 * the callback; it must not throw/unwind. No result-resize retry can repeat an
 * operation. Backup names and recovery are owned by Rust. */
typedef void (*qimgv_file_result_fn)(void *user, int code, int native_error, const uint8_t *detail, size_t detail_len,
                                     const uint8_t *path, size_t path_len, int source_removed);
/* Stable FileOpResult code table shared by the Rust transaction and Qt UI. */
enum qimgv_file_result_code {
    QIMGV_FILE_RESULT_SUCCESS = 0,
    QIMGV_FILE_RESULT_DESTINATION_FILE_EXISTS = 1,
    QIMGV_FILE_RESULT_DESTINATION_DIR_EXISTS = 2,
    QIMGV_FILE_RESULT_SOURCE_NOT_WRITABLE = 3,
    QIMGV_FILE_RESULT_DESTINATION_NOT_WRITABLE = 4,
    QIMGV_FILE_RESULT_SOURCE_DOES_NOT_EXIST = 5,
    QIMGV_FILE_RESULT_DESTINATION_DOES_NOT_EXIST = 6,
    QIMGV_FILE_RESULT_DIRECTORY_NOT_EMPTY = 7,
    QIMGV_FILE_RESULT_NOTHING_TO_DO = 8,
    QIMGV_FILE_RESULT_SOURCE_NOT_REMOVED = 9,
    QIMGV_FILE_RESULT_OTHER_ERROR = 10
};
enum qimgv_file_displace_operation {
    QIMGV_FILE_DISPLACE_RENAME_NO_REPLACE = 0,
    QIMGV_FILE_DISPLACE_BACKUP = 1,
    QIMGV_FILE_DISPLACE_RESTORE = 2
};
int qimgv_file_displace(int operation, const char *source_utf8, const char *destination_utf8,
                        qimgv_file_result_fn callback, void *user);
/* One-entry transaction using qimgv_file_transfer_operation. Directory trees
 * are planned by the caller. */
enum qimgv_file_transfer_operation {
    QIMGV_FILE_TRANSFER_COPY = 0,
    QIMGV_FILE_TRANSFER_MOVE = 1,
    QIMGV_FILE_TRANSFER_RENAME = 2
};
int qimgv_file_transfer(const char *source_utf8, const char *destination_utf8, int operation, int overwrite,
                        qimgv_file_result_fn callback, void *user);

/* Restore entry timestamps without following symlinks. Signed Unix milliseconds. */
int qimgv_file_restore_timestamps(const char *path_utf8, int64_t modified_ms, int64_t accessed_ms,
                                  qimgv_file_result_fn callback, void *user);

/* Name order, as the engine sorts listings: <0, 0 or >0 like strcmp.
 * sort_mode must be QIMGV_SORT_NAME or QIMGV_SORT_NAME_DESC (the size and time
 * modes need metadata this function does not take; anything else is treated as
 * ascending name order). Pure and thread-safe — it exists so a caller outside
 * this library can sort by the SAME rule instead of approximating it with a
 * collator, which is what made sibling navigation disagree with the view on
 * names that differ only in case. */
int qimgv_engine_compare_names(const char *a, const char *b, int sort_mode);

#ifdef __cplusplus
}
#endif
