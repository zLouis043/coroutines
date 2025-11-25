#include "coroutine.h"

#ifdef _WIN32
    #include <Windows.h>
    #include <winbase.h>
#else
    #include <ucontext.h>
    #include <unistd.h>
    #include <sys/mman.h>
#endif

#include <stdlib.h>
#include <string.h>
#include <assert.h>

#define CO_ENV_STACK_SIZE (255)
#define CO_STACK_SIZE (1024 * 16)

typedef struct Co_Env_Internal Co_Env_Internal;
typedef enum Co_Stack_Val_Type Co_Stack_Val_Type;
typedef union Co_Stack_Val Co_Stack_Val;
typedef struct Co_Stack_Entry Co_Stack_Entry;
typedef struct Co_Internal Co_Internal;

enum Co_Stack_Val_Type {
    CO_TYPE_BOOL,
    CO_TYPE_CHAR,
    CO_TYPE_INT,
    CO_TYPE_FLOAT,
    CO_TYPE_DOUBLE,
    CO_TYPE_PTR,
    CO_TYPE_OBJ
};

union Co_Stack_Val {
    bool as_bool;
    char as_char;
    int as_int;
    float as_float;
    double as_double;
    void* as_ptr;
    struct {
        void* ptr;
        size_t size;
        free_fn destructor;
    } as_obj;
};

struct Co_Stack_Entry {
    Co_Stack_Val_Type type;
    Co_Stack_Val val;
};

struct Co_Internal {
#if defined(_WIN32)
    void* fiber;
#else
    ucontext_t context;
    char* stack_mem;
    void* raw_alloc_ptr;
    size_t raw_alloc_sz;
#endif
    bool finished;
    co_fn f;
    Co_Stack_Entry *stack;
    size_t stack_size;
    size_t sp;
    Co_Result last_error;
};

typedef struct {
    Co_Internal* co;
    uint32_t generation;
    bool occupied;
} Co_Slot;

static uint32_t g_next_env_id = 1;

struct Co_Env_Internal {
    int current_co_index;
    Co_Slot coroutines[CO_ENV_STACK_SIZE];
    size_t coroutines_count;

    uint32_t id;

#if defined(_WIN32)
    void* main_fiber;
#else
    ucontext_t main_context;
#endif
};

static _Thread_local Co_Env_Internal* g_current_env = NULL;

static void _set_error(Co_Internal* c, Co_Result err) {
    if (c && c->last_error == CO_OK) {
        c->last_error = err;
    }
}

static void _clean_value(Co_Stack_Entry* v) {
    if (v->type == CO_TYPE_OBJ && v->val.as_obj.destructor) {
        v->val.as_obj.destructor(v->val.as_ptr);
    }
    memset(v, 0, sizeof(*v));
}

Co_Internal* _get_co_ptr(Co_Env_Internal* env, Coroutine co){
    if (!env) return NULL;

    if (co.index == -1) {
        if (env->current_co_index == -1) return NULL;
        return env->coroutines[env->current_co_index].co;
    }

    if (co.index < 0 || co.index >= CO_ENV_STACK_SIZE) return NULL;

    if (co.env_id != env->id) {
        assert(0 && "Coroutine belongs to a different environment! Call co_set_env() first.");
        return NULL;
    }

    Co_Slot* slot = &env->coroutines[co.index];

    if (!slot->occupied) return NULL;
    if (slot->generation != co.generation) return NULL;

    return slot->co;
}

static void _entry_point() {
    Co_Env_Internal* e = co_get_env();
    Co_Internal* co = _get_co_ptr(e, CO_SELF);
    co->f();
    co->finished = true;
    
    while(co->sp > 0) {
        _clean_value(&co->stack[--co->sp]);
    }

    co_yield();
}

#if defined(_WIN32)
static void __stdcall _win_entry(void* param) {
    _entry_point(g_current_env);
}
#else
static void _posix_entry() {
    _entry_point(g_current_env);
}
#endif



Co_Env co_env_create(){
    Co_Env_Internal* env = calloc(1, sizeof(*env));

    env->id = g_next_env_id++;
    env->current_co_index = -1;

    for(int i=0; i< CO_ENV_STACK_SIZE; i++) {
        env->coroutines[i].generation = 1;
        env->coroutines[i].occupied = false;
    }

#if defined(_WIN32)
    env->main_fiber = ConvertThreadToFiber(NULL);
#endif

    if(!g_current_env) co_set_env(env);

    return env;
}

void co_env_destroy(Co_Env env) {

    if (g_current_env == env) g_current_env = NULL;

    Co_Env_Internal* e = env;
    for(int i = 0; i < CO_ENV_STACK_SIZE; i++){
        Co_Slot* slot = &e->coroutines[i];
        if (slot->occupied) {
            Co_Internal* c = slot->co;
            assert(c->finished && "Before destroying the environment all coroutines must be finished");
            while(c->sp > 0) _clean_value(&c->stack[--c->sp]);
#if defined(_WIN32)
            DeleteFiber(c->fiber);
#else
            free(c->stack_mem);
#endif
            free(c->stack);
            free(c);
        }
    }
    free(e);
}

void co_set_env(Co_Env env){
    g_current_env = env;
}

Co_Env co_get_env(){
    return g_current_env;
}

Coroutine co_create(co_fn f){
    return co_create_ex(f, CO_STACK_SIZE);
}

Coroutine co_create_ex(co_fn f, size_t stack_size){
    Co_Env_Internal* e = co_get_env();

    int slot_idx = -1;
    for(int i=0; i< CO_ENV_STACK_SIZE; i++) {
        if (!e->coroutines[i].occupied) {
            slot_idx = i;
            break;
        }
    }

    assert(slot_idx != -1 && "Max coroutines limit reached");

    Co_Slot* slot = &e->coroutines[slot_idx];

    Co_Internal* co = calloc(1, sizeof(Co_Internal));

    co->f = f;
    co->sp = 0;
    co->stack = calloc(stack_size, sizeof(Co_Stack_Entry));
    co->stack_size = stack_size;

#if defined(_WIN32)
    co->fiber = CreateFiber(stack_size, _win_entry, e);
#else
    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size < 0) page_size = 4096;

    size_t total_size = stack_size + page_size;

    void* mem = mmap(NULL, total_size, 
                     PROT_READ | PROT_WRITE, 
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (mem == MAP_FAILED) {
        free(co->stack);
        free(co);
        assert(0 && "mmap failed");
        return (Coroutine){-1,0,0}; 
    }

    if (mprotect(mem, page_size, PROT_NONE) == -1) {
        munmap(mem, total_size);
        assert(0 && "mprotect failed");
        return (Coroutine){-1,0,0}; 
    }

    co->raw_alloc_ptr = mem;
    co->raw_alloc_sz = total_size;

    co->stack_mem = (char*)mem + page_size;

    getcontext(&co->context);
    co->context.uc_stack.ss_sp = co->stack_mem;
    co->context.uc_stack.ss_size = stack_size;
    co->context.uc_link = &e->main_context; 
    makecontext(&co->context, _posix_entry, 0);
#endif
    slot->co = co;
    slot->occupied = true;

    Coroutine handle;
    handle.index = slot_idx;
    handle.generation = slot->generation;
    handle.env_id = e->id;

    return handle;
}

void co_destroy(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    if(!c) return;
    assert(c->finished && "Cannot destroy running coroutine");

    while(c->sp > 0) _clean_value(&c->stack[--c->sp]);
    
    free(c->stack);

#if defined(_WIN32)
    DeleteFiber(c->fiber);
#else
    if (c->raw_alloc_ptr) {
        munmap(c->raw_alloc_ptr, c->raw_alloc_sz);
    }
    free(c->stack_mem);
#endif
    free(c);

    Co_Env_Internal* env = co_get_env();
    Co_Slot* slot = &env->coroutines[co.index];

    slot->co = NULL;
    slot->occupied = false;
    slot->generation++;
}

bool co_finished(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);
    return c->finished;
}

void co_yield(){
    Co_Env_Internal * e = co_get_env();
#if defined(_WIN32)
    SwitchToFiber(e->main_fiber);
#else
    Co_Internal* curr = e->coroutines[e->current_co_index].co;
    swapcontext(&curr->context, &e->main_context);
#endif
}

Co_Result co_resume(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);
    Co_Env_Internal * e = co_get_env();

    if (!c) return CO_ERR_INVALID_HANDLE;
    if (c->last_error != CO_OK) return c->last_error;

    if (c->finished) return CO_ERR_COROUTINE_FINISHED;

    int prev = e->current_co_index;
    e->current_co_index = co.index;

    co_set_env(e);
    
#if defined(_WIN32)
    SwitchToFiber(c->fiber);
#else
    swapcontext(&e->main_context, &c->context);
#endif
    
    e->current_co_index = prev; 
    
    return c->last_error;
}

Co_Result co_reset(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);
    if (!c) return CO_ERR_INVALID_HANDLE;

    if (!c->finished && c->sp > 0) { 
        return CO_ERR_INVALID_HANDLE;
    }

    c->finished = false;
    c->last_error = CO_OK;

    while(c->sp > 0) {
        _clean_value(&c->stack[--c->sp]);
    }
    c->sp = 0;

#if defined(_WIN32)
    DeleteFiber(c->fiber);
    c->fiber = CreateFiber(c->stack_size, _win_entry, co_get_env());
    if (!c->fiber) return CO_ERR_INVALID_HANDLE;
#else
    Co_Env_Internal* e = co_get_env();
    
    getcontext(&c->context);
    c->context.uc_stack.ss_sp = c->stack_mem;
    c->context.uc_stack.ss_size = c->stack_size;
    c->context.uc_link = &e->main_context;
    makecontext(&c->context, _posix_entry, 0);
#endif
    return CO_OK;
}

Co_Result co_last_error(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);
    return c->last_error;
}

const char* co_strerror(Co_Result err){
    switch(err){
        case CO_OK: return "CO_OK";
        case CO_ERR_COROUTINE_FINISHED: return "CO_ERR_COROUTINE_FINISHED";
        case CO_ERR_IDX_OUT_OF_BOUNDS: return "CO_ERR_IDX_OUT_OF_BOUNDS";
        case CO_ERR_INVALID_HANDLE: return "CO_ERR_INVALID_HANDLE";
        case CO_ERR_STACK_OVERFLOW: return "CO_ERR_STACK_OVERFLOW";
    }
    return NULL;
}

void co_push_int(Coroutine co, int val){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    if(!c || c->last_error != CO_OK) return;

    if(c->sp >= c->stack_size) {
        _set_error(c, CO_ERR_STACK_OVERFLOW);
        return;
    }

    _clean_value(&c->stack[c->sp]);

    c->stack[c->sp].type = CO_TYPE_INT;
    c->stack[c->sp].val.as_int = val;
    c->sp++;
}

void co_push_bool(Coroutine co, bool val){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    if(!c || c->last_error != CO_OK) return;

    if(c->sp >= c->stack_size) {
        _set_error(c, CO_ERR_STACK_OVERFLOW);
        return;
    }

    _clean_value(&c->stack[c->sp]);

    c->stack[c->sp].type = CO_TYPE_BOOL;
    c->stack[c->sp].val.as_bool = val;
    c->sp++;
}

void co_push_char(Coroutine co, char val){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    if(!c || c->last_error != CO_OK) return;

    if(c->sp >= c->stack_size) {
        _set_error(c, CO_ERR_STACK_OVERFLOW);
        return;
    }

    _clean_value(&c->stack[c->sp]);

    c->stack[c->sp].type = CO_TYPE_CHAR;
    c->stack[c->sp].val.as_char = val;
    c->sp++;
}

void co_push_float(Coroutine co, float val){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    if(!c || c->last_error != CO_OK) return;

    if(c->sp >= c->stack_size) {
        _set_error(c, CO_ERR_STACK_OVERFLOW);
        return;
    }

    _clean_value(&c->stack[c->sp]);

    c->stack[c->sp].type = CO_TYPE_FLOAT;
    c->stack[c->sp].val.as_float = val;
    c->sp++;
}

void co_push_double(Coroutine co, double val){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    if(!c || c->last_error != CO_OK) return;

    if(c->sp >= c->stack_size) {
        _set_error(c, CO_ERR_STACK_OVERFLOW);
        return;
    }

    _clean_value(&c->stack[c->sp]);

    c->stack[c->sp].type = CO_TYPE_DOUBLE;
    c->stack[c->sp].val.as_double = val;
    c->sp++;
}

void co_push_ptr(Coroutine co, void* val){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    if(!c || c->last_error != CO_OK) return;

    if(c->sp >= c->stack_size) {
        _set_error(c, CO_ERR_STACK_OVERFLOW);
        return;
    }

    _clean_value(&c->stack[c->sp]);

    c->stack[c->sp].type = CO_TYPE_PTR;
    c->stack[c->sp].val.as_ptr = val;
    c->sp++;
}

void co_push_string(Coroutine co, const char* val, size_t len){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    if(!c || c->last_error != CO_OK) return;

    if(c->sp >= c->stack_size) {
        _set_error(c, CO_ERR_STACK_OVERFLOW);
        return;
    }

    _clean_value(&c->stack[c->sp]);

    c->stack[c->sp].type = CO_TYPE_OBJ;

    void* str = malloc(len + 1);
    memcpy(str, val, len);
    ((char*)str)[len] = '\0';

    c->stack[c->sp].val.as_obj.ptr = str;
    c->stack[c->sp].val.as_obj.size = len;
    c->stack[c->sp].val.as_obj.destructor = free;
    c->sp++;
}

void co_push_obj(Coroutine co, void* val, size_t size_of_obj, free_fn f){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    if(!c || c->last_error != CO_OK) return;

    if(c->sp >= c->stack_size) {
        _set_error(c, CO_ERR_STACK_OVERFLOW);
        return;
    }

    _clean_value(&c->stack[c->sp]);

    c->stack[c->sp].type = CO_TYPE_OBJ;

    void* str = malloc(size_of_obj);
    memcpy(str, val, size_of_obj);

    c->stack[c->sp].val.as_obj.ptr = str;
    c->stack[c->sp].val.as_obj.size = size_of_obj;
    c->stack[c->sp].val.as_obj.destructor = f ? f : free;
    c->sp++;
}

int co_peek_int(Coroutine co, int idx){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    int abs_idx = c->sp + idx;
    if(abs_idx < 0 || abs_idx >= c->sp){
        _set_error(c, CO_ERR_IDX_OUT_OF_BOUNDS);
        return 0;
    }

    if(abs_idx >= 0 && abs_idx < c->sp && c->stack[abs_idx].type == CO_TYPE_INT){
        return c->stack[abs_idx].val.as_int;
    }

    return 0;
}

bool co_peek_bool(Coroutine co, int idx){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    int abs_idx = c->sp + idx;
    if(abs_idx < 0 || abs_idx >= c->sp){
        _set_error(c, CO_ERR_IDX_OUT_OF_BOUNDS);
        return false;
    }

    if(abs_idx >= 0 && abs_idx < c->sp && c->stack[abs_idx].type == CO_TYPE_BOOL){
        return c->stack[abs_idx].val.as_bool;
    }

    return false;
}

char co_peek_char(Coroutine co, int idx){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    int abs_idx = c->sp + idx;
    if(abs_idx < 0 || abs_idx >= c->sp){
        _set_error(c, CO_ERR_IDX_OUT_OF_BOUNDS);
        return 0;
    }

    if(abs_idx >= 0 && abs_idx < c->sp && c->stack[abs_idx].type == CO_TYPE_CHAR){
        return c->stack[abs_idx].val.as_char;
    }

    return 0;
}

float co_peek_float(Coroutine co, int idx){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    int abs_idx = c->sp + idx;
    if(abs_idx < 0 || abs_idx >= c->sp){
        _set_error(c, CO_ERR_IDX_OUT_OF_BOUNDS);
        return 0;
    }

    if(abs_idx >= 0 && abs_idx < c->sp && c->stack[abs_idx].type == CO_TYPE_FLOAT){
        return c->stack[abs_idx].val.as_float;
    }

    return 0;
}

double co_peek_double(Coroutine co, int idx){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    int abs_idx = c->sp + idx;
    if(abs_idx < 0 || abs_idx >= c->sp){
        _set_error(c, CO_ERR_IDX_OUT_OF_BOUNDS);
        return 0;
    }

    if(abs_idx >= 0 && abs_idx < c->sp && c->stack[abs_idx].type == CO_TYPE_DOUBLE){
        return c->stack[abs_idx].val.as_double;
    }

    return 0;
}

void* co_peek_ptr(Coroutine co, int idx){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);

    int abs_idx = c->sp + idx;
    if(abs_idx < 0 || abs_idx >= c->sp){
        _set_error(c, CO_ERR_IDX_OUT_OF_BOUNDS);
        return 0;
    }

    if(abs_idx >= 0 && abs_idx < c->sp && (c->stack[abs_idx].type == CO_TYPE_PTR || c->stack[abs_idx].type == CO_TYPE_OBJ)){
        if(c->stack[abs_idx].type == CO_TYPE_PTR){
            return c->stack[abs_idx].val.as_ptr;
        }else{
            return c->stack[abs_idx].val.as_obj.ptr;
        }
    }

    return 0;
}

int co_pop_int(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);
    if(c->sp <= 0) return 0;
    int val = co_peek_int(co, -1);
    c->sp--;
    return val;
}

bool co_pop_bool(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);
    if(c->sp <= 0) return 0;
    bool val = co_peek_bool(co, -1);
    c->sp--;
    return val;
}

char co_pop_char(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);
    if(c->sp <= 0) return 0;
    char val = co_peek_char(co, -1);
    c->sp--;
    return val;
}

float co_pop_float(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);
    if(c->sp <= 0) return 0;
    float val = co_peek_float(co, -1);
    c->sp--;
    return val;
}

double co_pop_double(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);
    if(c->sp <= 0) return 0;
    double val = co_peek_double(co, -1);
    c->sp--;
    return val;
}

void* co_pop_ptr(Coroutine co){
    Co_Internal* c = _get_co_ptr(co_get_env(), co);
    if(c->sp <= 0) return 0;

    int idx = c->sp - 1;
    void* val = co_peek_ptr(co, -1);
    if(c->stack[idx].type == CO_TYPE_OBJ){
        c->stack[idx].val.as_obj.destructor = NULL;
        c->stack[idx].type = CO_TYPE_PTR;
    }

    c->sp--;
    return val;
}