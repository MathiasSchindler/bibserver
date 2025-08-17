#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>

#define INITIAL_HT_CAP (1 << 24) // Kapazität für die große ISBN-Hashtabelle (ca. 16 Mio)

#pragma pack(push, 1)

// Die Struktur am Anfang der Binärdatei
typedef struct {
    char     magic[8];         // "ISBNv1.0"
    uint64_t file_size;        // Gesamtgröße der Datei
    uint64_t htab_capacity;    // Kapazität der Hashtabelle
    uint64_t record_count;     // Anzahl der Bucheinträge
    uint64_t htab_offset;      // Offset zum Beginn der Hashtabelle
    uint64_t records_offset;   // Offset zum Beginn der Records
    uint64_t strings_offset;   // Offset zum Beginn des String-Blobs
} FileHeader;

// Ein Slot in der finalen Hashtabelle (wie im Server)
typedef struct {
    uint64_t offset;   // Hier: Index des CompactRecord im Record-Array
    uint16_t isbn_len; // Länge des ISBN-Strings
} HSlot;

// Ein einzelner, kompakter Bucheintrag
typedef struct {
    uint32_t isbn_offset;
    uint32_t author_offset;
    uint32_t title_offset;
    uint32_t publisher_offset;
    uint32_t place_offset;
    uint16_t year; // Jahr als Zahl, nicht als String
} CompactRecord;

#pragma pack(pop)


// --- Hashtabelle für die String-Deduplizierung während des Builds ---
typedef struct BuildHt_entry {
    char* key;
    uint32_t offset; // Offset im finalen String-Blob
    struct BuildHt_entry* next;
} BuildHt_entry;

typedef struct {
    BuildHt_entry** buckets;
    size_t capacity;
    uint32_t current_offset; // Nächster freier Offset im String-Blob
} BuildHt;


// --- Hash-Funktion ---
static inline uint64_t fnv1a64(const char *s, size_t n) {
    const uint64_t FNV_OFFSET = 1469598103934665603ULL;
    const uint64_t FNV_PRIME  = 1099511628211ULL;
    uint64_t h = FNV_OFFSET;
    for (size_t i = 0; i < n; ++i) { h ^= (unsigned char)s[i]; h *= FNV_PRIME; }
    return h;
}

// --- Build-Hashtabellen-Funktionen ---
BuildHt* build_ht_create(size_t capacity) {
    BuildHt* table = malloc(sizeof(BuildHt));
    table->capacity = capacity;
    table->buckets = calloc(capacity, sizeof(BuildHt_entry*));
    table->current_offset = 0;
    return table;
}

// Gibt den Offset für einen String zurück, fügt ihn bei Bedarf hinzu
uint32_t build_ht_get_offset(BuildHt* table, const char* value, size_t len) {
    if (!value) return 0xFFFFFFFF;
    uint64_t hash = fnv1a64(value, len);
    size_t index = (size_t)(hash & (uint64_t)(table->capacity - 1));

    for (BuildHt_entry* e = table->buckets[index]; e; e = e->next) {
        if (strlen(e->key) == len && memcmp(e->key, value, len) == 0) {
            return e->offset;
        }
    }
    
    // Neuer String
    BuildHt_entry* new_entry = malloc(sizeof(BuildHt_entry));
    new_entry->key = malloc(len + 1);
    memcpy(new_entry->key, value, len);
    new_entry->key[len] = '\0';
    new_entry->offset = table->current_offset;
    new_entry->next = table->buckets[index];
    table->buckets[index] = new_entry;
    
    table->current_offset += (uint32_t)(len + 1); // inkl. Null-Terminator
    return new_entry->offset;
}

void build_ht_destroy(BuildHt* table) {
    for (size_t i = 0; i < table->capacity; ++i) {
        for (BuildHt_entry* e = table->buckets[i]; e; ) {
            BuildHt_entry* next = e->next;
            free(e->key);
            free(e);
            e = next;
        }
    }
    free(table->buckets);
    free(table);
}


// --- Hauptprogramm ---
int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <input_file.txt> <output_file.bin>\n", argv[0]);
        return 1;
    }
    const char* infile = argv[1];
    const char* outfile = argv[2];

    FILE* fp_in = fopen(infile, "r");
    if (!fp_in) {
        perror("Konnte Input-Datei nicht öffnen");
        return 1;
    }

    // === 1. DURCHLAUF: Analyse und Speicherberechnung ===
    printf("1. Durchlauf: Analysiere Strings und berechne Speicher...\n");

    BuildHt* ht_isbn      = build_ht_create(1 << 24);
    BuildHt* ht_author    = build_ht_create(1 << 21);
    BuildHt* ht_title     = build_ht_create(1 << 22);
    BuildHt* ht_publisher = build_ht_create(1 << 19);
    BuildHt* ht_place     = build_ht_create(1 << 17);

    char* line = NULL;
    size_t len = 0;
    ssize_t read;
    size_t line_count = 0;

    while ((read = getline(&line, &len, fp_in)) != -1) {
        if (read > 0 && line[read - 1] == '\n') line[read - 1] = '\0';
        
        char* parts[7] = {0};
        char* token = line;
        int i = 0;
        while(token && i < 7) {
            char* next = strchr(token, '|');
            if(next) { *next = '\0'; parts[i++] = token; token = next + 1; }
            else { parts[i++] = token; token = NULL; }
        }

        if (parts[0]) build_ht_get_offset(ht_isbn, parts[0], strlen(parts[0]));
        if (parts[1]) build_ht_get_offset(ht_author, parts[1], strlen(parts[1]));
        if (parts[2]) build_ht_get_offset(ht_title, parts[2], strlen(parts[2]));
        // Jahr wird nicht gededupliziert
        if (parts[4]) build_ht_get_offset(ht_publisher, parts[4], strlen(parts[4]));
        if (parts[5]) build_ht_get_offset(ht_place, parts[5], strlen(parts[5]));
        
        line_count++;
    }
    
    uint64_t htab_capacity = 1;
    while(htab_capacity < line_count * 2) htab_capacity <<= 1;
    
    uint64_t strings_size = (uint64_t)ht_isbn->current_offset + ht_author->current_offset + ht_title->current_offset + ht_publisher->current_offset + ht_place->current_offset;
    uint64_t total_size = sizeof(FileHeader) + (htab_capacity * sizeof(HSlot)) + (line_count * sizeof(CompactRecord)) + strings_size;

    printf(" - Zeilen gefunden: %zu\n", line_count);
    printf(" - Kapazität der Hashtabelle: %llu\n", (unsigned long long)htab_capacity);
    printf(" - Gesamtgröße des String-Blobs: %.2f MB\n", (double)strings_size / 1024 / 1024);
    printf(" - Finale Dateigröße: %.2f MB\n", (double)total_size / 1024 / 1024);

    // === Speicher für die finale Datei allokieren ===
    printf("Allokiere %.2f MB Speicher für die Binärdatei...\n", (double)total_size / 1024 / 1024);
    char* buffer = calloc(1, total_size);
    if (!buffer) {
        fprintf(stderr, "Fehler bei der Speicherallokierung!\n");
        return 1;
    }

    // Pointer auf die Sektionen im Buffer setzen
    FileHeader* header  = (FileHeader*)buffer;
    HSlot* htab    = (HSlot*)(buffer + sizeof(FileHeader));
    CompactRecord* records = (CompactRecord*)((char*)htab + htab_capacity * sizeof(HSlot));
    char* strings = (char*)records + line_count * sizeof(CompactRecord);
    
    // String-Blobs füllen
    uint32_t current_string_offset = 0;
    // Helper macro to copy strings
    #define POPULATE_STRINGS(ht) \
        for(size_t i = 0; i < ht->capacity; ++i) { \
            for(BuildHt_entry* e = ht->buckets[i]; e; e = e->next) { \
                memcpy(strings + current_string_offset + e->offset, e->key, strlen(e->key) + 1); \
            } \
        } \
        current_string_offset += ht->current_offset;

    POPULATE_STRINGS(ht_isbn);
    POPULATE_STRINGS(ht_author);
    POPULATE_STRINGS(ht_title);
    POPULATE_STRINGS(ht_publisher);
    POPULATE_STRINGS(ht_place);


    // === 2. DURCHLAUF: Speicher füllen ===
    printf("2. Durchlauf: Fülle Speicherstrukturen...\n");
    rewind(fp_in);
    size_t record_idx = 0;
    size_t mask = htab_capacity - 1;

    while ((read = getline(&line, &len, fp_in)) != -1) {
        if (read > 0 && line[read - 1] == '\n') line[read - 1] = '\0';
        
        char* parts[7] = {0};
        char* token = line;
        int i = 0;
        while(token && i < 7) {
            char* next = strchr(token, '|');
            if(next) { *next = '\0'; parts[i++] = token; token = next + 1; }
            else { parts[i++] = token; token = NULL; }
        }

        if(!parts[0]) continue;
        
        // CompactRecord füllen
        CompactRecord* rec = &records[record_idx];
        rec->isbn_offset      = build_ht_get_offset(ht_isbn,      parts[0], strlen(parts[0]));
        rec->author_offset    = build_ht_get_offset(ht_author,    parts[1], parts[1] ? strlen(parts[1]) : 0) + ht_isbn->current_offset;
        rec->title_offset     = build_ht_get_offset(ht_title,     parts[2], parts[2] ? strlen(parts[2]) : 0) + ht_isbn->current_offset + ht_author->current_offset;
        rec->year             = parts[3] ? (uint16_t)atoi(parts[3]) : 0;
        rec->publisher_offset = build_ht_get_offset(ht_publisher, parts[4], parts[4] ? strlen(parts[4]) : 0) + ht_isbn->current_offset + ht_author->current_offset + ht_title->current_offset;
        rec->place_offset     = build_ht_get_offset(ht_place,     parts[5], parts[5] ? strlen(parts[5]) : 0) + ht_isbn->current_offset + ht_author->current_offset + ht_title->current_offset + ht_publisher->current_offset;
        
        // Eintrag in die finale Server-Hashtabelle
        uint16_t isbn_len = (uint16_t)strlen(parts[0]);
        uint64_t h = fnv1a64(parts[0], isbn_len);
        size_t idx = (size_t)(h & mask);
        while(htab[idx].isbn_len != 0) {
            idx = (idx + 1) & mask;
        }
        htab[idx].offset = record_idx;
        htab[idx].isbn_len = isbn_len;

        record_idx++;
    }

    // === Header füllen ===
    strcpy(header->magic, "ISBNv1.0");
    header->file_size = total_size;
    header->htab_capacity = htab_capacity;
    header->record_count = line_count;
    header->htab_offset = sizeof(FileHeader);
    header->records_offset = header->htab_offset + (htab_capacity * sizeof(HSlot));
    header->strings_offset = header->records_offset + (line_count * sizeof(CompactRecord));

    // === Datei schreiben ===
    printf("Schreibe finale Datei '%s'...\n", outfile);
    FILE* fp_out = fopen(outfile, "wb");
    if (!fp_out) {
        perror("Konnte Output-Datei nicht erstellen");
        free(buffer);
        return 1;
    }
    fwrite(buffer, 1, total_size, fp_out);

    // --- Aufräumen ---
    fclose(fp_in);
    fclose(fp_out);
    free(buffer);
    if(line) free(line);
    build_ht_destroy(ht_isbn);
    build_ht_destroy(ht_author);
    build_ht_destroy(ht_title);
    build_ht_destroy(ht_publisher);
    build_ht_destroy(ht_place);

    printf("Erfolgreich abgeschlossen!\n");
    return 0;
}