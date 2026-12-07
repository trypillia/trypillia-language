#ifndef TRYPILLIA_EMBEDDED_H
#define TRYPILLIA_EMBEDDED_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct trypillia_vm trypillia_vm_t;

typedef enum trypillia_status
{
    TRYPILLIA_OK = 0,
    TRYPILLIA_ERR_COMPILE = 1,
    TRYPILLIA_ERR_RUNTIME = 2,
    TRYPILLIA_ERR_INVALID_ARG = 3,
    TRYPILLIA_ERR_BYTECODE = 4,
    TRYPILLIA_ERR_INTERRUPTED = 5,        /* aborted by trypillia_interrupt() or a step hook */
    TRYPILLIA_ERR_INSTRUCTION_LIMIT = 6,  /* exceeded trypillia_set_instruction_limit() */
    TRYPILLIA_ERR_OUT_OF_MEMORY = 7,      /* exceeded trypillia_set_memory_limit() or the allocator failed */
    TRYPILLIA_ERR_NOT_FOUND = 8           /* global symbol not found in trypillia_call() / trypillia_get_global() */
} trypillia_status_t;

typedef enum trypillia_val_type
{
    TRYPILLIA_VAL_NIL = 0,
    TRYPILLIA_VAL_BOOL = 1,
    TRYPILLIA_VAL_NUMBER = 2,
    TRYPILLIA_VAL_STRING = 3,
    TRYPILLIA_VAL_BYTES = 4
} trypillia_val_type_t;

typedef struct trypillia_val
{
    trypillia_val_type_t type;
    union
    {
        int boolean;
        double number;
        const char *string;
        struct
        {
            const uint8_t *data;
            size_t len;
        } bytes;
    } as;
} trypillia_val_t;

static inline trypillia_val_t trypillia_val_nil(void)
{
    trypillia_val_t v;
    v.type = TRYPILLIA_VAL_NIL;
    v.as.number = 0.0;
    return v;
}

static inline trypillia_val_t trypillia_val_bool(int b)
{
    trypillia_val_t v;
    v.type = TRYPILLIA_VAL_BOOL;
    v.as.boolean = b ? 1 : 0;
    return v;
}

static inline trypillia_val_t trypillia_val_number(double n)
{
    trypillia_val_t v;
    v.type = TRYPILLIA_VAL_NUMBER;
    v.as.number = n;
    return v;
}

static inline trypillia_val_t trypillia_val_string(const char *s)
{
    trypillia_val_t v;
    v.type = TRYPILLIA_VAL_STRING;
    v.as.string = s;
    return v;
}

static inline trypillia_val_t trypillia_val_bytes(const uint8_t *data, size_t len)
{
    trypillia_val_t v;
    v.type = TRYPILLIA_VAL_BYTES;
    v.as.bytes.data = data;
    v.as.bytes.len = len;
    return v;
}

typedef void (*trypillia_print_fn)(const char *text, void *user_data);
typedef trypillia_val_t (*trypillia_native_fn)(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv,
                                             void *user_data);

typedef int (*trypillia_http_request_fn)(const char *method, const char *url, const char *body, char *out_buf,
                                         size_t out_cap, size_t *out_len, char *err_buf, size_t err_cap,
                                         void *user_data);

typedef struct trypillia_net_transport
{
    trypillia_http_request_fn http_request;
    void *(*tcp_connect)(const char *host, int port, char *err_buf, size_t err_cap, void *user_data);
    void *(*tcp_listen)(int port, char *err_buf, size_t err_cap, void *user_data);
    void *(*tcp_accept)(void *handle, void *user_data);
    int (*tcp_send)(void *handle, const char *data, size_t len, void *user_data);
    int (*tcp_recv)(void *handle, char *buf, size_t cap, void *user_data);
    void (*tcp_close)(void *handle, void *user_data);
    void *user_data;
} trypillia_net_transport_t;

trypillia_vm_t *trypillia_vm_create(void);
void trypillia_vm_destroy(trypillia_vm_t *vm);

void trypillia_set_print_callback(trypillia_vm_t *vm, trypillia_print_fn cb, void *user_data);
void trypillia_set_net_transport(trypillia_vm_t *vm, const trypillia_net_transport_t *transport);

/* Optional sleep handler for Time.sleep(ms) in embedded hosts (RTOS ticks, simulated clocks,
 * or low-power tickless idle). Pass fn = NULL to restore the platform default (vTaskDelay on
 * ESP-IDF, nanosleep/Sleep on POSIX/Windows). */
typedef void (*trypillia_sleep_fn)(uint32_t ms, void *user_data);
void trypillia_set_sleep_callback(trypillia_vm_t *vm, trypillia_sleep_fn fn, void *user_data);

/* Step hook, invoked from the interpreter loop every `interval` instructions (0 = default 1024).
 * Return non-zero to abort the running script with TRYPILLIA_ERR_INTERRUPTED. Typical uses:
 * feeding a task watchdog (esp_task_wdt_reset), yielding to an RTOS scheduler, or enforcing a
 * wall-clock deadline. Pass fn = NULL to remove the hook. */
typedef int (*trypillia_step_fn)(trypillia_vm_t *vm, void *user_data);
void trypillia_set_step_hook(trypillia_vm_t *vm, trypillia_step_fn fn, uint32_t interval, void *user_data);

/* Optional file module loader for `import "..."` and `load "..."` in embedded mode.
 * `path` is the resolved path (relative to `current_file` when present).
 * Return 0 on success after allocating `*out_source` (`*out_size` bytes, NUL-terminated or raw)
 * via malloc(), and optionally `*out_canonical` via malloc() for deduplication (both freed by Trypillia).
 * Return non-zero on failure and optionally write a diagnostic into `err_buf` (`err_cap` bytes). */
typedef int (*trypillia_module_loader_fn)(const char *path, const char *current_file, char **out_source,
                                          size_t *out_size, char **out_canonical, char *err_buf, size_t err_cap,
                                          void *user_data);
void trypillia_set_module_loader(trypillia_vm_t *vm, trypillia_module_loader_fn fn, void *user_data);

/* Maximum number of VM instructions a single eval / exec / call may run (0 = unlimited).
 * The limit is enforced in step-interval granularity; exceeding it yields
 * TRYPILLIA_ERR_INSTRUCTION_LIMIT. The counter restarts for every top-level run. */
void trypillia_set_instruction_limit(trypillia_vm_t *vm, uint64_t max_instructions);

/* Ask the running script to stop. Safe to call from another thread or an ISR-deferred task.
 * The script stops with TRYPILLIA_ERR_INTERRUPTED. A request made while the VM is idle is
 * discarded when the next run starts. */
void trypillia_interrupt(trypillia_vm_t *vm);

/* Soft cap on the VM heap (estimated bytes of live script objects, 0 = unlimited). Once the
 * estimate passes the cap the collector runs; if that does not free enough, the script stops
 * with TRYPILLIA_ERR_OUT_OF_MEMORY instead of exhausting the device heap. Native allocations
 * such as File.read honour the cap too. Allocator failures (std::bad_alloc) are reported with
 * the same status. Pick a cap comfortably below the free heap of the target, since runtime
 * overhead outside script objects is not counted. */
void trypillia_set_memory_limit(trypillia_vm_t *vm, size_t max_bytes);
size_t trypillia_heap_estimate(const trypillia_vm_t *vm);
trypillia_status_t trypillia_register_native(trypillia_vm_t *vm, const char *name, int arity, trypillia_native_fn fn,
                                             void *user_data);

trypillia_status_t trypillia_eval(trypillia_vm_t *vm, const char *source, const char *filename);
trypillia_status_t trypillia_compile_to_bytecode(trypillia_vm_t *vm, const char *source, const char *filename,
                                                 uint8_t **out_data, size_t *out_size);
void trypillia_free_bytecode(uint8_t *data);
trypillia_status_t trypillia_exec_bytecode(trypillia_vm_t *vm, const uint8_t *data, size_t size);

/* Call a global Trypillia function or registered native by name with C arguments.
 * `out_result` may be NULL if the return value is not needed. Non-primitive return values
 * (lists, maps, instances, etc.) are returned as TRYPILLIA_VAL_NIL.
 * Any returned TRYPILLIA_VAL_STRING pointer is owned by the VM and stays valid until the next
 * trypillia_call, trypillia_get_global, trypillia_eval, trypillia_exec_bytecode, or trypillia_vm_destroy. */
trypillia_status_t trypillia_call(trypillia_vm_t *vm, const char *name, int argc, const trypillia_val_t *args,
                                  trypillia_val_t *out_result);

/* Read or write a global variable in the VM. String values read via trypillia_get_global
 * follow the same VM-owned lifetime rule as trypillia_call. */
trypillia_status_t trypillia_get_global(trypillia_vm_t *vm, const char *name, trypillia_val_t *out_value);
trypillia_status_t trypillia_set_global(trypillia_vm_t *vm, const char *name, trypillia_val_t value);

const char *trypillia_last_error(const trypillia_vm_t *vm);
void trypillia_gc_collect(trypillia_vm_t *vm);
size_t trypillia_bytes_allocated(const trypillia_vm_t *vm);

#ifdef __cplusplus
}
#endif

#endif // TRYPILLIA_EMBEDDED_H
