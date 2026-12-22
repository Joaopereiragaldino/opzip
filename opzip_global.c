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
    int pronto;                 // 0 = Vazio/Lendo ; 1 = Pronto para empacotar ; Funciona como um semáforo 
} Slot;


// Regiões críticas (Variáveis compartilhadas entre as threads)

char *arquivo_buffer = NULL; 
size_t tamanho_arquivo = 0; 
int num_blocos = 0;          // Quantidade total de blocos que o arquivo foi dividido
int tam_bloco = 1024 * 1024; // Tamanho de cada bloco 
int num_threads = 0;      
int K = 0;                   // Tamanho do buffer circular (quantidade de slots/prateleiras)

// Controle de Distribuição de Blocos 
int proximo_bloco_id = 0;    // Contador que diz qual é o próximo bloco disponível para compressão
pthread_mutex_t mutex_bloco = PTHREAD_MUTEX_INITIALIZER; // Cadeado(lock) para proteger o proximo_bloco_id

// Essas duas variáveis garantem que duas threads nunca peguem o mesmo bloco para comprimir

// Controle do Buffer Circular
Slot *buffer_circular;       // Array que funciona como nosso buffer circular
int *bloco_esperado_no_slot; // Diz qual bloco especificamente cada slot está aceitando agora
pthread_mutex_t mutex_buffer = PTHREAD_MUTEX_INITIALIZER; // Cadeado geral do buffer circular (Lock)
pthread_cond_t cond_prod = PTHREAD_COND_INITIALIZER;      // Para acordar Produtores (Variável de condição)
pthread_cond_t cond_cons = PTHREAD_COND_INITIALIZER;      // Para acordar o Consumidor (Variável de condição)


// Thread Produtora (O Operário que faz a compressão RLE)
void *produtor(void *arg) {
    while (1) { // Loop contínuo: o operário trabalha até não ter mais blocos
        int meu_bloco;
        
        // Pegar o próximo bloco dinamicamente 
        pthread_mutex_lock(&mutex_bloco);       // Tranca o balcão
        meu_bloco = proximo_bloco_id++;         // Pega o número do bloco e já soma +1 para o próximo operário
        pthread_mutex_unlock(&mutex_bloco);     // Destranca o balcão

        // Se o número que pegou for maior que a quantidade de blocos, o trabalho acabou. Sai do loop.
        if (meu_bloco >= num_blocos) break;

        // Calcular os limites deste bloco dentro do arquivo
        size_t inicio = (size_t)meu_bloco * tam_bloco; // Descobre o byte inicial
        size_t fim = inicio + tam_bloco;               // Descobre onde o bloco deveria terminar
        if (fim > tamanho_arquivo) fim = tamanho_arquivo; // Se o final passar do tamanho do arquivo, corta a sobra
        size_t tamanho_real = fim - inicio;            // Quantidade exata de letras que este bloco tem

        // Preparar a memória para a compressão
        // Pior caso: Nenhuma letra se repete. Cada 1 byte vira 5 bytes (4 da contagem + 1 da letra).
        char *temp_out = malloc(tamanho_real * 5); 
        size_t offset = 0; // Cursor que anota em qual posição da memória 'temp_out' estamos escrevendo

        // Lógica de Compressão RLE -> Run-Lenght Enconding 

        /*
        A ideia do RLE é puramente baseada em contar repetições consecutivas. 
        Em vez de o computador guardar a mesma informação várias vezes seguidas ocupando espaço à toa na memória ou no HD, 
        ele agrupa essa sequência e guarda apenas duas coisas:
        A quantidade de vezes que o dado se repete (o comprimento).
        Qual é o dado propriamente dito.

        */

        if (tamanho_real > 0) { // Só comprime se o bloco não estiver vazio
            int count = 1;      // Começa contando 1 (a própria letra atual)
            char curr = arquivo_buffer[inicio]; // Salva qual é a primeira letra da sequência
            
            // Varre o bloco a partir da segunda letra até o final
            for (size_t i = inicio + 1; i < fim; i++) {
                if (arquivo_buffer[i] == curr) {
                    count++; // A letra repetiu ; Só aumenta a contagem
                } else {
                    // A sequência quebrou (apareceu uma letra diferente). Hora de salvar.
                    // Copia os 4 bytes do número inteiro (count) para a memória
                    memcpy(temp_out + offset, &count, sizeof(int));
                    // Copia o 1 byte da letra (curr) logo após o número (offset + 4)
                    memcpy(temp_out + offset + 4, &curr, sizeof(char));
                    
                    offset += 5; // Avança o cursor 5 espaços para o próximo grupo
                    curr = arquivo_buffer[i]; // Atualiza a letra atual para essa nova que apareceu
                    count = 1;   // Reinicia a contagem para 1
                }
            }
            // Grava o último registro que ficou "preso" nas variáveis
            memcpy(temp_out + offset, &count, sizeof(int));
            memcpy(temp_out + offset + 4, &curr, sizeof(char));
            offset += 5; // Atualiza o tamanho total final compactado
        }

        // Sincronização e Inserção no Buffer Circular
        int pos = meu_bloco % K; // Descobre qual a posição (slot) correta usando o resto da divisão
        
        pthread_mutex_lock(&mutex_buffer); // Tranca o acesso ao buffer circular
        
        // Espera até que este slot específico esteja liberado para receber este bloco
        // (Evita que blocos novos atropelem blocos velhos que ainda não foram escritos)
        while (bloco_esperado_no_slot[pos] != meu_bloco) {
            pthread_cond_wait(&cond_prod, &mutex_buffer); // Vai dormir e solta o cadeado
        }

        // Slot liberado Preenche a prateleira com as informações
        buffer_circular[pos].indice_bloco = meu_bloco;
        buffer_circular[pos].dados_comprimidos = temp_out;
        buffer_circular[pos].tamanho_comprimido = offset;
        buffer_circular[pos].pronto = 1; // Avisa que os dados já podem ser retirados

        // Acorda a Consumidora
        pthread_cond_broadcast(&cond_cons);
        pthread_mutex_unlock(&mutex_buffer); // Destranca o acesso ao buffer
    }
    return NULL; // O operário encerra o expediente
}


// Thread Consumidora (O Empacotador que escreve ordenadamente)
void *consumidor(void *arg) {
    int proximo_a_escrever = 0; // Segue uma ordem estrita, começando sempre do bloco 0
    
    // Trabalha até que todos os blocos do arquivo tenham sido escritos
    while (proximo_a_escrever < num_blocos) {
        int pos = proximo_a_escrever % K; // Descobre em qual slot deve procurar o próximo bloco

        pthread_mutex_lock(&mutex_buffer); // Tranca o acesso ao buffer circular
        
        // Espera se o slot estiver vazio (pronto == 0) OU se o bloco que está lá dentro não é o bloco da vez
        while (buffer_circular[pos].pronto == 0 || buffer_circular[pos].indice_bloco != proximo_a_escrever) {
            pthread_cond_wait(&cond_cons, &mutex_buffer); // Vai dormir e solta o cadeado
        }

        // O bloco certo está pronto
        // Escreve no arquivo de saída (stdout) tudo de uma vez
        if (buffer_circular[pos].tamanho_comprimido > 0) {
            fwrite(buffer_circular[pos].dados_comprimidos, 1, buffer_circular[pos].tamanho_comprimido, stdout);
        }

        // Faxina da prateleira 
        free(buffer_circular[pos].dados_comprimidos);
        buffer_circular[pos].pronto = 0; // Marca o slot como vazio novamente
        
        // Atualiza a regra: este slot acabou de esvaziar, o próximo bloco que ele aceitará é o (atual + K)
        bloco_esperado_no_slot[pos] = proximo_a_escrever + K;

        // Pega o alto-falante e grita para acordar todos os Produtores que estavam esperando espaço
        pthread_cond_broadcast(&cond_prod);
        pthread_mutex_unlock(&mutex_buffer); // Destranca o buffer

        proximo_a_escrever++; // Passa para o próximo bloco da sequência lógica
    }
    return NULL; // Termina a empacotagem
}


// 'O Gerente'
int main(int argc, char *argv[]) {
    int opt;
    num_threads = get_nprocs(); 

    // Leitura dos argumentos opcionais pelo terminal (-t, -b, -k)
    while ((opt = getopt(argc, argv, "t:b:k:")) != -1) {
        switch (opt) {
            case 't': num_threads = atoi(optarg); break; // Transforma texto em número (atoi)
            case 'b': tam_bloco = atoi(optarg); break;
            case 'k': K = atoi(optarg); break;          // Tamanho do buffer circular
            default: // Se o usuário digitar algo errado, ensina como usar
                fprintf(stderr, "Uso: %s [-t N] [-b TAM_BLOCO] [-k K] arquivo > arquivo.oz\n", argv[0]);
                exit(EXIT_FAILURE);
        }
    }

    // Se o usuário não configurou K, define a regra padrão de segurança do projeto
    if (K == 0) K = 2 * num_threads; 

    // Verifica se sobrou algum argumento (que deve ser o nome do arquivo de entrada)
    if (optind >= argc) {
        fprintf(stderr, "Faltou o argumento com o nome do arquivo.\n");
        exit(EXIT_FAILURE);
    }

    char *nome_arquivo = argv[optind]; // Pega o nome do arquivo de entrada

    // Abertura e Leitura do Arquivo
    FILE *f = fopen(nome_arquivo, "rb"); // Abre o arquivo em modo Leitura Binária
    if (!f) { // Se não encontrou o arquivo, exibe o erro 
        perror("Erro ao abrir o arquivo");
        exit(EXIT_FAILURE);
    }

    // Joga todo o arquivo na memória RAM de uma vez
    fseek(f, 0, SEEK_END);          // Vai até o último byte do arquivo
    tamanho_arquivo = ftell(f);     // Anota em qual byte parou (isso dá o tamanho total do arquivo)
    rewind(f);                      // Volta o cursor para o começo do arquivo (byte 0)

    if (tamanho_arquivo > 0) {
        arquivo_buffer = malloc(tamanho_arquivo); // Aloca RAM do tamanho exato do arquivo
        // Lê tudo de uma vez. Se a leitura for diferente do tamanho esperado, dá erro.
        if (fread(arquivo_buffer, 1, tamanho_arquivo, f) != tamanho_arquivo) {
            perror("Erro ao ler o arquivo inteiro");
            exit(EXIT_FAILURE);
        }
    }
    fclose(f); // O arquivo físico no HD não é mais necessário, já está tudo na RAM

    // Calcula de forma segura quantos blocos existirão 
    num_blocos = (tamanho_arquivo + tam_bloco - 1) / tam_bloco;

    // Inicialização das Prateleiras (Buffer Circular)
    buffer_circular = malloc(K * sizeof(Slot));
    bloco_esperado_no_slot = malloc(K * sizeof(int));
    
    // Arruma as prateleiras iniciais: Slot 0 espera o Bloco 0, Slot 1 espera o Bloco 1 e assim por diante
    for (int i = 0; i < K; i++) {
        buffer_circular[i].pronto = 0;
        bloco_esperado_no_slot[i] = i; 
    }

    // Criação das Threads
    // Aloca um array para gerenciar os "crachás" de todas as threads produtoras
    pthread_t *threads_produtoras = malloc(num_threads * sizeof(pthread_t));
    pthread_t thread_consumidora; // Crachá da consumidora

    // Dá o start em todos os produtores, passando a função 'produtor'
    for (int i = 0; i < num_threads; i++) {
        pthread_create(&threads_produtoras[i], NULL, produtor, NULL);
    }
    // Dá o start na consumidora
    pthread_create(&thread_consumidora, NULL, consumidor, NULL);

    // Junção das Threads
    // O gerente ('main') pausa aqui e espera que as threads informem que terminaram o serviço
    for (int i = 0; i < num_threads; i++) {
        pthread_join(threads_produtoras[i], NULL);
    }
    pthread_join(thread_consumidora, NULL); // Espera a consumidora escrever o último bloco

    // Devolução dos Recursos (Evitar vazamento de memória)
    free(arquivo_buffer);
    free(buffer_circular);
    free(bloco_esperado_no_slot);
    free(threads_produtoras);

    return 0; 
}