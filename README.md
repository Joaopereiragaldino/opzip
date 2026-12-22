# OPZIP — Compressor Paralelo RLE com Sincronização Fina por Slot

Compressor de arquivos multithread em **C (POSIX Threads)** baseado em *Run-Length Encoding* (RLE), projetado com padrão Produtor-Consumidor sobre buffer circular limitado e **locks granulares por slot** para máxima concorrência com escrita estritamente ordenada.

---

## 📌 Resumo do Projeto

Inspirado no desafio clássico `pzip` de Sistemas Operacionais (*OSTEP*), o **OPZIP** divide arquivos em blocos de tamanho configurável, distribui a compressão dinamicamente entre múltiplas threads trabalhadoras e garante que a thread consumidora grave os blocos comprimidos na saída padrão (`stdout`) na ordem exata do arquivo original (`0, 1, 2, ...`), permitindo restauração *byte a byte* pelo descompressor `ounzip`.

O repositório inclui duas implementações para análise comparativa de engenharia de desempenho:
- `opzip_global.c`: versão *baseline* com mutex único protegendo o buffer circular;
- `opzip_sincro.c`: versão otimizada com **sincronização independente por posição (slot)** do buffer circular.

## 🎯 Problema Resolvido

Ao paralelizar a compressão de um arquivo, dois desafios clássicos de concorrência surgem:
1. **Inversão de Ordem:** Threads terminam blocos em tempos distintos (dependendo da entropia dos dados e do escalonador do SO), mas o fluxo de saída comprimido precisa preservar a sequência original dos blocos.
2. **Gargalo de Contenção Global:** Usar um único `pthread_mutex_t` para todo o buffer circular serializa produtores e consumidor, desperdiçando núcleos de CPU e gerando *wakeups* desnecessários.

O **OPZIP** resolve ambos mantendo um vetor `bloco_esperado_no_slot[pos]` (onde cada slot `i` só aceita a sequência `i, i + K, i + 2K...`) protegido por **um mutex e duas variáveis de condição exclusivos para cada slot**.

## 🛠️ Tecnologias Utilizadas

- **Linguagem:** C (C11 / GNU C)
- **Concorrência:** POSIX Threads (`pthread_mutex_t`, `pthread_cond_t`)
- **APIs de Sistema Linux:** `getopt`, `sys/sysinfo.h` (`get_nprocs()`)
- **Build & Qualidade:** GNU Make, GCC (`-Wall -Werror -O`), **ThreadSanitizer (`-fsanitize=thread`)** para verificação contra *data races*

## 🏗️ Arquitetura e Decisões Técnicas

```mermaid
flowchart LR
    A["Arquivo em RAM\n(Dividido em N Blocos)"] --> B["Contador Dinâmico\n(mutex_bloco)"]
    B --> P1["Thread Produtora 1\n(Compressão RLE)"]
    B --> P2["Thread Produtora 2\n(Compressão RLE)"]
    B --> PN["Thread Produtora T\n(Compressão RLE)"]
    P1 --> S0["Slot 0\n(mutex_slot[0])"]
    P2 --> S1["Slot 1\n(mutex_slot[1])"]
    PN --> SK["Slot K-1\n(mutex_slot[K-1])"]
    S0 --> C["Thread Consumidora\n(Escrita Ordenada 0..N-1)"]
    S1 --> C
    SK --> C
    C --> OUT["stdout (.oz)"]
```

### Decisões Técnicas de Destaque:
- **Alocação Dinâmica de Trabalho (*Work Stealing / Dynamic Scheduling*):** Em vez de dividir blocos estaticamente entre as threads, cada produtora busca o próximo índice livre em `proximo_bloco_id++`. Se um bloco for mais lento, as demais threads absorvem a fila naturalmente.
- **Sincronização por Slot (`pos = bloco % K`):** Produtores que comprimem blocos mapeados para slots distintos inserem seus resultados no buffer **em paralelo real**, sem disputar lock entre si nem bloquear a thread consumidora quando ela lê outro slot.
- **Formato Binário RLE Determinístico:** Cada corrida de caracteres consecutivos gera `5 bytes` (`4 bytes` do contador inteiro + `1 byte` do símbolo), com buffer temporário pré-alocado para o pior caso (`5 * tamanho_real`), evitando realocações (`realloc`) dentro da região crítica.
- **Zero Vazamento de Memória e Zero *Data Races*:** Todos os mutexes, variáveis de condição e buffers dinâmicos são destruídos/liberados ao término, e o alvo `make tsan` valida a execução sob o *ThreadSanitizer*.

## 📸 Screenshots / Demonstração

> *(Espaço reservado para terminal mostrando benchmark com `time ./opzip` variando `-t 1`, `-t 2`, `-t 4` e validação `make tsan` / `make test`)*
> - `[ ] TODO: Adicionar captura do terminal executando make test e make tsan no WSL 2 / Linux`
> - `[ ] TODO: Adicionar gráfico ou tabela de speedup (1 vs 2 vs 4 threads)`

## 🚀 Como Executar Localmente

> **Ambiente:** Linux ou Windows via **WSL 2** (utiliza headers POSIX e `sys/sysinfo.h`).

### 1. Compilar e Validar
```bash
# Compila a versão principal com sincronização por slot (opzip)
make

# Compila o descompressor e executa o teste automatizado de integridade (diff byte a byte)
make test

# (Opcional) Compila com ThreadSanitizer para auditar ausência de condições de corrida
make tsan

# (Opcional) Compila a versão baseline com lock global para benchmark
make global
```

### 2. Uso via Linha de Comando
```bash
# Sintaxe: ./opzip [-t NUM_THREADS] [-b TAM_BLOCO_BYTES] [-k SLOTS_BUFFER] <arquivo> > <saida.oz>
./opzip -t 4 -b 1048576 -k 8 entrada.txt > saida.oz

# Descomprimir e conferir integridade
./ounzip saida.oz > restaurado.txt
diff entrada.txt restaurado.txt
```
- `-t N`: quantidade de threads produtoras (padrão: número de núcleos lógicos via `get_nprocs()`).
- `-b TAM`: tamanho de cada bloco em bytes (padrão: `1048576` = 1 MiB).
- `-k K`: número de slots do buffer circular (padrão: `2 * N`).

---

## 👥 Autores
Desenvolvido por **João Marcello Galdino Pereira** e **Gabriel Pivetta Loss** — Sistemas Operacionais (UFMT).
