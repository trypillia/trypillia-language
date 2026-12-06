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
    TRYPILLIA_ERR_BYTECODE = 4
} trypillia_status_t;

typedef enum trypillia_val_type
{
    TRYPILLIA_VAL_NIL = 0,
    TRYPILLIA_VAL_BOOL = 1,
    TRYPILLIA_VAL_NUMBER = 2,
    TRYPILLIA_VAL_STRING = 3
} trypillia_val_type_t;

typedef struct trypillia_val
{
    trypillia_val_type_t type;
    union
    {
        int boolean;
        double number;
        const char *string;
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
trypillia_status_t trypillia_register_native(trypillia_vm_t *vm, const char *name, int arity, trypillia_native_fn fn,
                                             void *user_data);

trypillia_status_t trypillia_eval(trypillia_vm_t *vm, const char *source, const char *filename);
trypillia_status_t trypillia_compile_to_bytecode(trypillia_vm_t *vm, const char *source, const char *filename,
                                                 uint8_t **out_data, size_t *out_size);
void trypillia_free_bytecode(uint8_t *data);
trypillia_status_t trypillia_exec_bytecode(trypillia_vm_t *vm, const uint8_t *data, size_t size);

const char *trypillia_last_error(const trypillia_vm_t *vm);
void trypillia_gc_collect(trypillia_vm_t *vm);
size_t trypillia_bytes_allocated(const trypillia_vm_t *vm);

#ifdef __cplusplus
}
#endif

#endif // TRYPILLIA_EMBEDDED_H
