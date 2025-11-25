#include <stdio.h>
#include "coroutine.h"
#include "Windows.h"

void co_hello(){
    for(int i = 0; i < 10; i++){
        printf("[%2d] Hello world\n", i);
        co_yield();
    }
}

void co_timer(){
    double t = co_pop_double(CO_SELF);
    while(t >= 0.0){
        t -= 0.016;
        co_yield();
    }
}

int main(void){
    Co_Env env = co_env_create();
    co_set_env(env);

    Coroutine c1 = co_create(co_hello);
    Coroutine c2 = co_create(co_timer);

    co_push_double(c2, 5);

    Co_Result res = CO_OK;
    while(!co_finished(c1) || !co_finished(c2)){
        if(!co_finished(c1)){
            res = co_resume(c1);
            if(res != CO_OK) break;
        }
        
        if(!co_finished(c2)){
            res = co_resume(c2);
            if(res != CO_OK) break;
        }

        Sleep(16);
    }

    co_destroy(c1);
    co_destroy(c2);

    co_env_destroy(env);
    return 0;
}