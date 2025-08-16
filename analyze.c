#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>

// --- FNV-1a Hash (aus Ihrem Server-Code übernommen) ---
static inline uint64_t fnv1a64(const char *s, size_t n) {
    const uint64_t FNV_OFFSET = 1469598103934665603ULL;
    const uint64_t FNV_PRIME  = 1099511628211ULL;
    uint64_t h = FNV_OFFSET;
    for (size_t i = 0; i < n; ++i) {
        h ^= (unsigned char)s[i];
        h *= FNV_PRIME;
    }
    return h;
}

// --- Hashtabellen-Struktur für die Analyse ---
typedef struct Ht_entry {
    char* key;
    size_t count;
    struct Ht_entry* next;
} Ht_entry;

typedef struct {
    Ht_entry** buckets;
    size_t capacity;
    size_t unique_count;
    size_t total_count;
    size_t unique_strings_bytes;
    size_t total_strings_bytes;
} Ht;

// Erstellt eine neue Hashtabelle
Ht* ht_create(size_t capacity) {
    Ht* table = malloc(sizeof(Ht));
    if (!table) return NULL;
    table->capacity = capacity;
    table->buckets = calloc(capacity, sizeof(Ht_entry*));
    if (!table->buckets) {
        free(table);
        return NULL;
    }
    table->unique_count = 0;
    table->total_count = 0;
    table->unique_strings_bytes = 0;
    table->total_strings_bytes = 0;
    return table;
}

// Fügt einen String in die Hashtabelle ein oder erhöht den Zähler
void ht_insert(Ht* table, const char* value, size_t len) {
    if (!value || len == 0) return;

    uint64_t hash = fnv1a64(value, len);
    size_t index = (size_t)(hash & (uint64_t)(table->capacity - 1));

    Ht_entry* entry = table->buckets[index];
    while (entry) {
        if (strlen(entry->key) == len && memcmp(entry->key, value, len) == 0) {
            entry->count++;
            table->total_count++;
            table->total_strings_bytes += len;
            return;
        }
        entry = entry->next;
    }

    // Neuer Eintrag
    Ht_entry* new_entry = malloc(sizeof(Ht_entry));
    new_entry->key = malloc(len + 1);
    memcpy(new_entry->key, value, len);
    new_entry->key[len] = '\0';
    new_entry->count = 1;
    new_entry->next = table->buckets[index];
    table->buckets[index] = new_entry;
    
    table->unique_count++;
    table->total_count++;
    table->unique_strings_bytes += len;
    table->total_strings_bytes += len;
}

// Gibt den Speicher der Hashtabelle frei
void ht_destroy(Ht* table) {
    for (size_t i = 0; i < table->capacity; ++i) {
        Ht_entry* entry = table->buckets[i];
        while (entry) {
            Ht_entry* next = entry->next;
            free(entry->key);
            free(entry);
            entry = next;
        }
    }
    free(table->buckets);
    free(table);
}

// Hilfsfunktion zur formatierten Ausgabe von Bytes
void print_bytes(size_t bytes) {
    if (bytes > 1024 * 1024 * 1024) {
        printf("%.2f GB", (double)bytes / (1024 * 1024 * 1024));
    } else if (bytes > 1024 * 1024) {
        printf("%.2f MB", (double)bytes / (1024 * 1024));
    } else if (bytes > 1024) {
        printf("%.2f KB", (double)bytes / 1024);
    } else {
        printf("%zu B", bytes);
    }
}

void print_report(const char* name, Ht* table) {
    printf("Feld: '%s'\n", name);
    printf("------------------------------------\n");
    printf("- Einzigartige Einträge: %zu\n", table->unique_count);
    printf("- Größe d. einzigartigen Strings: "); print_bytes(table->unique_strings_bytes); printf("\n");
    printf("- Größe aller Strings (Original): "); print_bytes(table->total_strings_bytes); printf("\n");
    size_t savings = (table->total_strings_bytes > table->unique_strings_bytes) ? (table->total_strings_bytes - table->unique_strings_bytes) : 0;
    printf("- Mögliche Einsparung: "); print_bytes(savings); printf(" (%.2f%%)\n\n", 100.0 * savings / table->total_strings_bytes);
}

// --- Hauptprogramm ---
int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <dateiname>\n", argv[0]);
        return 1;
    }
    const char* filename = argv[1];
    
    FILE *fp = fopen(filename, "r");
    if (!fp) {
        perror("Fehler beim Öffnen der Datei");
        return 1;
    }
    
    struct stat st;
    if (stat(filename, &st) != 0) {
        perror("Fehler bei stat");
        fclose(fp);
        return 1;
    }

    printf("Analysiere Datei: %s (", filename);
    print_bytes(st.st_size);
    printf(")\n\n");

    // Hashtabellen für die relevanten Felder erstellen
    // Kapazität sollte eine Zweierpotenz sein
    size_t capacity = 1 << 16; // 65536
    Ht* ht_author = ht_create(capacity);
    Ht* ht_title = ht_create(capacity * 4); // Titel sind diverser
    Ht* ht_year = ht_create(1 << 8); // Jahre sind wenige
    Ht* ht_publisher = ht_create(capacity);
    Ht* ht_place = ht_create(capacity);
    
    char *line = NULL;
    size_t len = 0;
    ssize_t read;
    size_t line_count = 0;

    while ((read = getline(&line, &len, fp)) != -1) {
        if (read > 0 && line[read - 1] == '\n') {
            line[read - 1] = '\0'; // Newline entfernen
        }
        
        char* parts[7] = {0};
        char* token = line;
        int i = 0;
        while(token && i < 7) {
            char* next = strchr(token, '|');
            if (next) {
                *next = '\0';
                parts[i++] = token;
                token = next + 1;
            } else {
                parts[i++] = token;
                token = NULL;
            }
        }
        
        // Felder in die Hashtabellen einfügen
        if (parts[1]) ht_insert(ht_author, parts[1], strlen(parts[1]));
        if (parts[2]) ht_insert(ht_title, parts[2], strlen(parts[2]));
        if (parts[3]) ht_insert(ht_year, parts[3], strlen(parts[3]));
        if (parts[4]) ht_insert(ht_publisher, parts[4], strlen(parts[4]));
        if (parts[5]) ht_insert(ht_place, parts[5], strlen(parts[5]));
        
        line_count++;
        if (line_count % 1000000 == 0) {
            printf("... %zu Millionen Zeilen verarbeitet\n", line_count / 1000000);
        }
    }
    
    printf("\n--- Analyse-Bericht ---\n");
    printf("Gesamte Zeilen verarbeitet: %zu\n\n", line_count);

    print_report("Autor", ht_author);
    print_report("Titel", ht_title);
    print_report("Jahr", ht_year);
    print_report("Verlag", ht_publisher);
    print_report("Ort", ht_place);
    
    size_t total_unique_bytes = ht_author->unique_strings_bytes +
                                ht_title->unique_strings_bytes +
                                ht_year->unique_strings_bytes +
                                ht_publisher->unique_strings_bytes +
                                ht_place->unique_strings_bytes;

    size_t total_original_bytes = ht_author->total_strings_bytes +
                                  ht_title->total_strings_bytes +
                                  ht_year->total_strings_bytes +
                                  ht_publisher->total_strings_bytes +
                                  ht_place->total_strings_bytes;
                                  
    printf("====================================\n");
    printf("GESAMTBILANZ (ohne ISBN & DNB)\n");
    printf("------------------------------------\n");
    printf("Größe aller Strings (Original): "); print_bytes(total_original_bytes); printf("\n");
    printf("Größe nach Deduplizierung:    "); print_bytes(total_unique_bytes); printf("\n");
    size_t total_savings = total_original_bytes - total_unique_bytes;
    printf("Gesamteinsparung:             "); print_bytes(total_savings); printf(" (%.2f%%)\n", 100.0 * total_savings / total_original_bytes);

    // Aufräumen
    fclose(fp);
    if (line) free(line);
    ht_destroy(ht_author);
    ht_destroy(ht_title);
    ht_destroy(ht_year);
    ht_destroy(ht_publisher);
    ht_destroy(ht_place);

    return 0;
}