#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

typedef void* Co_Env;
typedef void (*co_fn)(void);
typedef void (*free_fn)(void*);

typedef struct {
    int32_t index; 
    uint32_t generation;
    uint32_t env_id;
} Coroutine;

typedef enum {
    CO_OK,
    CO_ERR_INVALID_HANDLE,
    CO_ERR_STACK_OVERFLOW,
    CO_ERR_IDX_OUT_OF_BOUNDS,
    CO_ERR_COROUTINE_FINISHED
} Co_Result;

#define CO_SELF ((Coroutine){-1, 0})

/*
    Create the environment in which the coroutines will be handled
*/
Co_Env co_env_create();

/*
    Destroy the coroutines environment
*/
void co_env_destroy(Co_Env env);

/*
    Set the current working environment 
*/
void   co_set_env(Co_Env env);

/*
    Retrieve the current working environment
*/
Co_Env co_get_env();

/*
    Create a coroutine without executing it
*/
Coroutine co_create(co_fn f);

/*
    Create a coroutine with a specific stack_size
*/
Coroutine co_create_ex(co_fn f, size_t stack_size);

/*
    Destroy a coroutine. If its still running, it wont destroy it, to avoid errors,
    so be careful
*/
void co_destroy(Coroutine co);

/*
    Returns true if a coroutine is finished, and false if it is not 
*/
bool co_finished(Coroutine co);

/*
    Yields the execution to the next routine in the environment
*/
void co_yield();

/*
    Resume the coroutine if it is not marked as finished
*/
Co_Result co_resume(Coroutine co);

/*
    Resets a finished coroutine to its initial state so it can be reused.
    Returns CO_ERR_INVALID_HANDLE if the coroutine is still running.
*/
Co_Result co_reset(Coroutine co);

/*
    Get the string describing the error
*/
const char* co_strerror(Co_Result err);

/*
    Get last error happened in a coroutine
*/
Co_Result co_last_error(Coroutine co);

/*
    As every coroutine has its own stack
    Stack manipulations functions where needed so we have for now push,peek and pop.
    On the memory management, in the library we have defined two kinds of types: 
        handled in the stack and outside.
    With every primitive type, the coroutine stack will handle them.
    With complex types as strings, arrays, objects, we have specifics push:

    If the value have to be handled by the stack, we have co_push_obj and co_push_string.
    These operations will take the pointer given, the size of the obj or the string, and 
    with the objects, a free function to call, if NULL, it will use the default free fn,
    then il will allocate a new object or string of the size given, push the ptr on the stack
    and copy the data from the original object/string to the new one. When the pointer is popped,
    or the stack is destroyed, the free fn will be called and the object/string freed.

    If the value is handled outside the coroutine, we just pass it as a pointer with co_push_ptr
    and use it around without problems, as the user needs to handle himself the memory.

    When we pop an object from the stack we are getting the ownership of that object from the stack
    so we have to handle it now
*/


void co_push_int(Coroutine co, int val);
void co_push_bool(Coroutine co, bool val);
void co_push_char(Coroutine co, char val);
void co_push_float(Coroutine co, float val);
void co_push_double(Coroutine co, double val);
void co_push_string(Coroutine co, const char* val, size_t len);
void co_push_ptr(Coroutine co, void* val);
void co_push_obj(Coroutine co, void* val, size_t size_of_obj, free_fn f);

int co_peek_int(Coroutine co, int idx);
bool co_peek_bool(Coroutine co, int idx);
char co_peek_char(Coroutine co, int idx);
float co_peek_float(Coroutine co, int idx);
double co_peek_double(Coroutine co, int idx);
void* co_peek_ptr(Coroutine co, int idx);

int co_pop_int(Coroutine co);
bool co_pop_bool(Coroutine co);
char co_pop_char(Coroutine co);
float co_pop_float(Coroutine co);
double co_pop_double(Coroutine co);
void* co_pop_ptr(Coroutine co);

