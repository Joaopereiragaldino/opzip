# Makefile — OPZIP (versão com sincronização por slot)
# Compila opzip_sincro.c, que implementa um buffer circular com mutex e cond por posição.

CC = gcc
CFLAGS = -Wall -Werror -pthread -O
TSAN_FLAGS = -Wall -Werror -pthread -fsanitize=thread -g

.PHONY: all global tsan test clean

# alvo padrão: compila o opzip a partir do código sincronizado por slot
all: opzip

opzip: opzip_sincro.c
	$(CC) $(CFLAGS) -o opzip opzip_sincro.c

# versão baseline com mutex global no buffer circular (para comparação de contenção)
global: opzip_global

opzip_global: opzip_global.c
	$(CC) $(CFLAGS) -o opzip_global opzip_global.c

# build com ThreadSanitizer (para detectar data races)
tsan: opzip_tsan

opzip_tsan: opzip_sincro.c
	$(CC) $(TSAN_FLAGS) -o opzip_tsan opzip_sincro.c

# descompressor de referência (fornecido no enunciado)
ounzip: ounzip.c
	$(CC) -Wall -Werror -O -o ounzip ounzip.c

# teste rápido com o exemplo aaabbbbbccd (e com o conteúdo estendido do teste.txt)
test: opzip ounzip
	./opzip teste.txt > teste.oz
	./ounzip teste.oz | diff - teste.txt && echo "OK: saída idêntica ao original"

clean:
	rm -f opzip opzip_global opzip_tsan ounzip *.oz *.o