#include <stdio.h>     
#include <stdlib.h>     
#include <pthread.h>    
#include <string.h>     
#include <unistd.h>     
#include <sys/sysinfo.h>
#include <getopt.h>     

// Estrutura do Slot do Buffer Circular (Nossa "prateleira" temporária)
typedef struct {
    int indice_bloco;           // Qual parte do arquivo original este slot guarda 
    char *dados_comprimidos;    // Ponteiro para o bloquinho de memória com o resultado do RLE
    size_t tamanho_comprimido;  // Quantos bytes o resultado ocupou de verdade
    int pronto;                 // 0 = Vazio/Lendo ; 1 = Pronto para empacotar
} Slot;

// Regiões críticas (Variáveis compartilhadas entre as threads)
char *arquivo_buffer = NULL; // Guarda o conteúdo do arquivo original inteiro na memória RAM
size_t tamanho_arquivo = 0;  // Tamanho total do arquivo em bytes
int num_blocos = 0;          // Quantidade total de blocos que o arquivo foi dividido
int tam_bloco = 1024 * 1024; // Tamanho de cada bloco 
int num_threads = 0;         // Quantidade de threads produtoras (operários)
int K = 0;                   // Tamanho do buffer circular (quantidade de slots/prateleiras)

// Controle de Distribuição de Blocos 
int proximo_bloco_id = 0;    // Contador que diz qual é o próximo bloco disponível para compressão
pthread_mutex_t mutex_bloco = PTHREAD_MUTEX_INITIALIZER; // Cadeado(lock) para proteger o proximo_bloco_id

// Controle do Buffer Circular
Slot *buffer_circular;       // Array que funciona como nosso buffer circular
int *bloco_esperado_no_slot; // Diz qual bloco especificamente cada slot está aceitando agora

// Sincronização por Posição (Um cadeado e alto-falantes para CADA slot)
pthread_mutex_t *mutex_buffer;
pthread_cond_t *cond_prod_slot;
pthread_cond_t *cond_cons_slot;

// Thread Produtora (O Operário que faz a compressão RLE)
void *produtor(void *arg) {
    while (1) { 
        int meu_bloco;
        
        // Pegar o próximo bloco dinamicamente 
        pthread_mutex_lock(&mutex_bloco);       
        meu_bloco = proximo_bloco_id++;         
        pthread_mutex_unlock(&mutex_bloco);     

        if (meu_bloco >= num_blocos) break;

        // Calcular os limites deste bloco 
        size_t inicio = (size_t)meu_bloco * tam_bloco; 
        size_t fim = inicio + tam_bloco;               
        if (fim > tamanho_arquivo) fim = tamanho_arquivo; 
        size_t tamanho_real = fim - inicio;            

        // Preparar a memória para a compressão (Pior caso de espaço)
        char *temp_out = malloc(tamanho_real * 5); 
        size_t offset = 0; 

        // Lógica de Compressão RLE
        if (tamanho_real > 0) { 
            int count = 1;      
            char curr = arquivo_buffer[inicio]; 
            
            for (size_t i = inicio + 1; i < fim; i++) {
                if (arquivo_buffer[i] == curr) {
                    count++; 
                } else {
                    memcpy(temp_out + offset, &count, sizeof(int));
                    memcpy(temp_out + offset + 4, &curr, sizeof(char));
                    offset += 5; 
                    curr = arquivo_buffer[i]; 
                    count = 1;   
                }
            }
            memcpy(temp_out + offset, &count, sizeof(int));
            memcpy(temp_out + offset + 4, &curr, sizeof(char));
            offset += 5; 
        }

        // Sincronização e Inserção no Buffer Circular POR POSIÇÃO
        int pos = meu_bloco % K; 
        
        pthread_mutex_lock(&mutex_buffer[pos]); // Tranca APENAS este slot
        
        while (bloco_esperado_no_slot[pos] != meu_bloco) {
            pthread_cond_wait(&cond_prod_slot[pos], &mutex_buffer[pos]); 
        }

        // Slot liberado. Preenche a prateleira com as informações
        buffer_circular[pos].indice_bloco = meu_bloco;
        buffer_circular[pos].dados_comprimidos = temp_out;
        buffer_circular[pos].tamanho_comprimido = offset;
        buffer_circular[pos].pronto = 1; 

        // Grita apenas no alto-falante deste slot específico
        pthread_cond_signal(&cond_cons_slot[pos]);
        pthread_mutex_unlock(&mutex_buffer[pos]); // Destranca APENAS este slot
    }
    return NULL; 
}


// Thread Consumidora (O Empacotador que escreve ordenadamente)
void *consumidor(void *arg) {
    int proximo_a_escrever = 0; 
    
    while (proximo_a_escrever < num_blocos) {
        int pos = proximo_a_escrever % K; 

        pthread_mutex_lock(&mutex_buffer[pos]); // Tranca APENAS este slot
        
        while (buffer_circular[pos].pronto == 0 || buffer_circular[pos].indice_bloco != proximo_a_escrever) {
            pthread_cond_wait(&cond_cons_slot[pos], &mutex_buffer[pos]); 
        }

        // Escreve no arquivo de saída (stdout) tudo de uma vez
        if (buffer_circular[pos].tamanho_comprimido > 0) {
            fwrite(buffer_circular[pos].dados_comprimidos, 1, buffer_circular[pos].tamanho_comprimido, stdout);
        }

        // Faxina da prateleira 
        free(buffer_circular[pos].dados_comprimidos);
        buffer_circular[pos].pronto = 0; 
        
        bloco_esperado_no_slot[pos] = proximo_a_escrever + K;

        // Grita no alto-falante deste slot para acordar os produtores
        pthread_cond_broadcast(&cond_prod_slot[pos]);
        pthread_mutex_unlock(&mutex_buffer[pos]); // Destranca APENAS este slot

        proximo_a_escrever++; 
    }
    return NULL; 
}


// FUNÇÃO PRINCIPAL
int main(int argc, char *argv[]) {
    int opt;
    num_threads = get_nprocs(); 

    while ((opt = getopt(argc, argv, "t:b:k:")) != -1) {
        switch (opt) {
            case 't': num_threads = atoi(optarg); break; 
            case 'b': tam_bloco = atoi(optarg); break;
            case 'k': K = atoi(optarg); break;
            default: 
                fprintf(stderr, "Uso: %s [-t N] [-b TAM_BLOCO] [-k K] arquivo > arquivo.oz\n", argv[0]);
                exit(EXIT_FAILURE);
        }
    }

    if (K == 0) K = 2 * num_threads; 

    if (optind >= argc) {
        fprintf(stderr, "Faltou o argumento com o nome do arquivo.\n");
        exit(EXIT_FAILURE);
    }

    char *nome_arquivo = argv[optind]; 

    FILE *f = fopen(nome_arquivo, "rb"); 
    if (!f) { 
        perror("Erro ao abrir o arquivo");
        exit(EXIT_FAILURE);
    }

    fseek(f, 0, SEEK_END);          
    tamanho_arquivo = ftell(f);     
    rewind(f);                      

    if (tamanho_arquivo > 0) {
        arquivo_buffer = malloc(tamanho_arquivo); 
        if (fread(arquivo_buffer, 1, tamanho_arquivo, f) != tamanho_arquivo) {
            perror("Erro ao ler o arquivo inteiro");
            exit(EXIT_FAILURE);
        }
    }
    fclose(f); 

    num_blocos = (tamanho_arquivo + tam_bloco - 1) / tam_bloco;

    // Inicialização das Prateleiras (Buffer Circular e Arrays de Sincronização)
    buffer_circular = malloc(K * sizeof(Slot));
    bloco_esperado_no_slot = malloc(K * sizeof(int));
    
    // Alocação dos cadeados e alto-falantes por posição
    mutex_buffer = malloc(K * sizeof(pthread_mutex_t));
    cond_prod_slot = malloc(K * sizeof(pthread_cond_t));
    cond_cons_slot = malloc(K * sizeof(pthread_cond_t));
    
    for (int i = 0; i < K; i++) {
        buffer_circular[i].pronto = 0;
        bloco_esperado_no_slot[i] = i; 
        
        // Inicializa o mutex e as condições específicas deste slot
        pthread_mutex_init(&mutex_buffer[i], NULL);
        pthread_cond_init(&cond_prod_slot[i], NULL);
        pthread_cond_init(&cond_cons_slot[i], NULL);
    }

    pthread_t *threads_produtoras = malloc(num_threads * sizeof(pthread_t));
    pthread_t thread_consumidora; 

    for (int i = 0; i < num_threads; i++) {
        pthread_create(&threads_produtoras[i], NULL, produtor, NULL);
    }
    pthread_create(&thread_consumidora, NULL, consumidor, NULL);

    for (int i = 0; i < num_threads; i++) {
        pthread_join(threads_produtoras[i], NULL);
    }
    pthread_join(thread_consumidora, NULL); 

    // Devolução dos Recursos (Evitar vazamento de memória - Memory Leak)
    // Primeiro destruímos as ferramentas de sincronização
    for (int i = 0; i < K; i++) {
        pthread_mutex_destroy(&mutex_buffer[i]);
        pthread_cond_destroy(&cond_prod_slot[i]);
        pthread_cond_destroy(&cond_cons_slot[i]);
    }
    
    free(mutex_buffer);
    free(cond_prod_slot);
    free(cond_cons_slot);
    
    free(arquivo_buffer);
    free(buffer_circular);
    free(bloco_esperado_no_slot);
    free(threads_produtoras);

    return 0; 
}