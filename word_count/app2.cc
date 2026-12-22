#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <vector>
#include <string>
#include <string.h>
#include <set>
#include "psu_mr.h"
#include "psu_dsm_system.h"
#include "psu_lock.h"

#define MAX_WORDS 81920

using namespace std;

struct keyvalue{
	char word[28];
	int value;
};
typedef struct keyvalue keyvalue;

keyvalue inp_kv[MAX_WORDS] __attribute__ ((aligned (4096)));
keyvalue out_kv[MAX_WORDS] __attribute__ ((aligned (4096)));
int total_words = 0;
int total_unique_words = 0;
int num_workers = 0;
vector<string> unique_words;

void setup(const char *filename) {
    set<string> s;
    FILE *fp = fopen(filename, "r");
    while (total_words < MAX_WORDS && fscanf(fp, "%27s", inp_kv[total_words].word) == 1) {
        inp_kv[total_words].value = 0;
        s.insert(inp_kv[total_words].word);
        total_words++;
    }
    fclose(fp);
    unique_words.assign(s.begin(), s.end());
    total_unique_words = (int)unique_words.size();
}

void* mapper(void *inpdata, void *opdata) {
    int start, end;
    keyvalue *kv = (keyvalue*) inpdata;
    task_split(total_words, &start, &end);
    psu_mutex_lock(1);
    for(int i=start; i<end; ++i) {
        kv[i].value = 1;
    }
    psu_mutex_unlock(1);
    return NULL;
}

void *reducer(void *ipdata, void *opdata) {
    keyvalue *input = (keyvalue*)ipdata;
    keyvalue *output = (keyvalue*)opdata;
    int start, end;
    task_split(total_unique_words, &start, &end);

    for(int i=start; i<end; ++i) {
        const char *key = unique_words[i].c_str();
        int count = 0;
        for(int j=0; j<total_words; ++j) {
            if(!strcmp(key, input[j].word)) count += input[j].value;
        }
        psu_mutex_lock(1);
        strcpy(output[i].word, key);
        output[i].value = count;
        psu_mutex_unlock(1);
    }
    return NULL;
}

int main(int argc, char *argv[]) {
    if(argc < 4) {
        printf("Format is ./app2 <num_workers> <input_file> <output_file\n");
		return 0;
    }

    num_workers = atoi(argv[1]);
    const char *input_file = argv[2];
    const char *output_file = argv[3];

    psu_dsm_register_datasegment(&inp_kv, sizeof(inp_kv));
    psu_dsm_register_datasegment(&out_kv, sizeof(out_kv));
    setup(input_file);
    psu_mr_setup(num_workers);

    psu_mr_map(&mapper, &inp_kv, &inp_kv);
    psu_mr_reduce(&reducer, &inp_kv, &out_kv);

    if (get_worker_id() == 0) {
        FILE *fp = fopen(output_file, "w");
        for(int i=0; i<total_unique_words; ++i) {
            fprintf(fp, "%s : %d\n", out_kv[i].word, out_kv[i].value);
        }
        fclose(fp);
    } else {
        sleep(60);
    }
    return 0;
}