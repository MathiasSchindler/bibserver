#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <time.h>
#include <stdatomic.h>

// --- Histogramm-Konfiguration ---
#define NUM_BUCKETS 10
const long BUCKET_LIMITS[NUM_BUCKETS] = {
    100, 250, 500, 1000, 2000, 5000, 10000, 25000, 50000, -1
};
const char* BUCKET_LABELS[NUM_BUCKETS] = {
    "< 100 µs", "100-250 µs", "250-500 µs", "500-1000 µs", "1-2 ms",
    "2-5 ms", "5-10 ms", "10-25 ms", "25-50 ms", "> 50 ms"
};

// --- Globale Variablen & Strukturen ---
unsigned long long global_histogram[NUM_BUCKETS] = {0};
pthread_mutex_t histogram_mutex;

typedef struct {
    int thread_id;
    char *hostname;
    int port;
    long total_requests;
    char **isbns;
    int isbn_count;
    atomic_ullong *found_count;      // NEU: Zähler für gefundene Einträge
    atomic_ullong *not_found_count;  // NEU: Zähler für nicht gefundene
    atomic_ullong *error_count;
    atomic_ullong *request_counter;
} worker_args_t;

// --- Hilfsfunktionen (unverändert) ---
char **load_isbns(const char *filename, int *count) {
    FILE *fp = fopen(filename, "r");
    if (!fp) {
        perror("Konnte ISBN-Datei nicht öffnen");
        return NULL;
    }
    char **isbns = malloc(sizeof(char*) * 10000);
    int capacity = 10000;
    *count = 0;
    char *line = NULL;
    size_t len = 0;
    while (getline(&line, &len, fp) != -1) {
        if (*count >= capacity) {
            capacity *= 2;
            isbns = realloc(isbns, sizeof(char*) * capacity);
        }
        char *separator = strchr(line, '|');
        if (separator) {
            char *isbn_start = separator + 1;
            char *isbn_end = strchr(isbn_start, '\n');
            if (isbn_end) *isbn_end = '\0';
            isbns[*count] = strdup(isbn_start);
            (*count)++;
        }
    }
    fclose(fp);
    if (line) free(line);
    return isbns;
}

void print_histogram(unsigned long long total_success) {
    printf("\n--- Latenz-Histogramm (alle erfolgreichen Anfragen) ---\n");
    if (total_success == 0) {
        printf("Keine erfolgreichen Anfragen zum Analysieren.\n");
        return;
    }
    unsigned long long max_in_bucket = 0;
    for (int i = 0; i < NUM_BUCKETS; i++) {
        if (global_histogram[i] > max_in_bucket) {
            max_in_bucket = global_histogram[i];
        }
    }
    const int max_bar_width = 40;
    for (int i = 0; i < NUM_BUCKETS; i++) {
        double percentage = (double)global_histogram[i] / total_success * 100.0;
        int bar_width = (max_in_bucket > 0) ? ((double)global_histogram[i] / max_in_bucket * max_bar_width) : 0;
        printf(" %-11s | %8llu (%5.1f%%) | ", BUCKET_LABELS[i], global_histogram[i], percentage);
        for(int j = 0; j < bar_width; j++) printf("#");
        printf("\n");
    }
}

// --- Worker-Thread ---
void *worker_thread(void *args) {
    worker_args_t *w_args = (worker_args_t *)args;
    struct sockaddr_in server_addr;
    char request_buffer[256];
    char response_buffer[1024];

    unsigned long long local_histogram[NUM_BUCKETS] = {0};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(w_args->port);
    inet_pton(AF_INET, w_args->hostname, &server_addr.sin_addr);

    while (atomic_fetch_add(w_args->request_counter, 1) < w_args->total_requests) {
        struct timespec req_start, req_end;
        int sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) {
            atomic_fetch_add(w_args->error_count, 1);
            continue;
        }
        if (connect(sock, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
            atomic_fetch_add(w_args->error_count, 1);
            close(sock);
            continue;
        }
        const char *isbn = w_args->isbns[rand() % w_args->isbn_count];
        int req_len = snprintf(request_buffer, sizeof(request_buffer),
                               "GET /%s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n",
                               isbn, w_args->hostname);
        
        clock_gettime(CLOCK_MONOTONIC, &req_start);
        if (send(sock, request_buffer, req_len, 0) < 0) {
            atomic_fetch_add(w_args->error_count, 1);
            close(sock);
            continue;
        }
        ssize_t bytes_received = recv(sock, response_buffer, sizeof(response_buffer) - 1, 0);
        clock_gettime(CLOCK_MONOTONIC, &req_end);
        close(sock);

        if (bytes_received > 0) {
            response_buffer[bytes_received] = '\0';
            if (strncmp(response_buffer, "HTTP/1.1", 8) == 0) {
                // --- KERNÄNDERUNG HIER ---
                // Prüfe den Inhalt der erfolgreichen Antwort
                if (strstr(response_buffer, "\"error\"") != NULL) {
                    atomic_fetch_add(w_args->not_found_count, 1);
                } else {
                    atomic_fetch_add(w_args->found_count, 1);
                }
                
                long latency_us = (req_end.tv_sec - req_start.tv_sec) * 1000000 +
                                  (req_end.tv_nsec - req_start.tv_nsec) / 1000;
                for (int i = 0; i < NUM_BUCKETS; i++) {
                    if (BUCKET_LIMITS[i] == -1 || latency_us < BUCKET_LIMITS[i]) {
                        local_histogram[i]++;
                        break;
                    }
                }
            } else {
                atomic_fetch_add(w_args->error_count, 1);
            }
        } else {
            atomic_fetch_add(w_args->error_count, 1);
        }
    }

    pthread_mutex_lock(&histogram_mutex);
    for (int i = 0; i < NUM_BUCKETS; i++) {
        global_histogram[i] += local_histogram[i];
    }
    pthread_mutex_unlock(&histogram_mutex);
    return NULL;
}

// --- Hauptprogramm ---
int main(int argc, char **argv) {
    if (argc != 6) {
        fprintf(stderr, "Verwendung: %s <hostname> <port> <threads> <requests> <isbns_file>\n", argv[0]);
        return 1;
    }
    char *hostname = argv[1];
    int port = atoi(argv[2]);
    int num_threads = atoi(argv[3]);
    long total_requests = atol(argv[4]);
    char *isbn_filename = argv[5];

    printf(" Lade ISBNs aus '%s'...\n", isbn_filename);
    int isbn_count = 0;
    char **isbns = load_isbns(isbn_filename, &isbn_count);
    if (!isbns || isbn_count == 0) { return 1; }
    printf(" ✔ %d ISBNs geladen.\n\n", isbn_count);
    
    printf("Starte Lasttest mit folgenden Parametern:\n");
    printf("  - Server:      %s:%d\n", hostname, port);
    printf("  - Concurrency: %d Threads\n", num_threads);
    printf("  - Anfragen:    %ld\n\n", total_requests);
    
    pthread_mutex_init(&histogram_mutex, NULL);
    
    pthread_t threads[num_threads];
    atomic_ullong found_count = 0;
    atomic_ullong not_found_count = 0;
    atomic_ullong error_count = 0;
    atomic_ullong request_counter = 0;

    worker_args_t worker_args = {
        .hostname = hostname, .port = port, .total_requests = total_requests,
        .isbns = isbns, .isbn_count = isbn_count,
        .found_count = &found_count, .not_found_count = &not_found_count,
        .error_count = &error_count, .request_counter = &request_counter
    };
    
    struct timespec start_time, end_time;
    clock_gettime(CLOCK_MONOTONIC, &start_time);
    for (int i = 0; i < num_threads; i++) {
        pthread_create(&threads[i], NULL, worker_thread, &worker_args);
    }
    for (int i = 0; i < num_threads; i++) {
        pthread_join(threads[i], NULL);
    }
    clock_gettime(CLOCK_MONOTONIC, &end_time);
    
    unsigned long long final_found = atomic_load(&found_count);
    unsigned long long final_not_found = atomic_load(&not_found_count);
    unsigned long long final_errors = atomic_load(&error_count);
    unsigned long long total_success = final_found + final_not_found;

    double duration = (end_time.tv_sec - start_time.tv_sec) + 
                      (end_time.tv_nsec - start_time.tv_nsec) / 1e9;
    double rps = (total_success + final_errors) / duration;

    // --- ANGEPASSTE AUSGABE ---
    printf("==========================================\n");
    printf("               TEST-ERGEBNIS\n");
    printf("==========================================\n");
    printf(" ✔️  Gefunden:         %llu\n", final_found);
    printf(" ❓ Nicht gefunden:    %llu (API-Erfolg)\n", final_not_found);
    printf(" ❌ Fehlgeschlagen:    %llu (Verbindungsfehler o.ä.)\n", final_errors);
    printf(" ⏱️  Gesamtdauer:       %.2f Sekunden\n", duration);
    printf(" 🚀 Durchsatz:         %.2f Anfragen/Sekunde\n", rps);
    printf("==========================================\n");

    print_histogram(total_success);
    pthread_mutex_destroy(&histogram_mutex);
    for (int i = 0; i < isbn_count; i++) free(isbns[i]);
    free(isbns);
    return 0;
}