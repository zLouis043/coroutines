main: main.c ./src/coroutine.c
	gcc -ggdb -o main main.c ./src/coroutine.c -I./src/