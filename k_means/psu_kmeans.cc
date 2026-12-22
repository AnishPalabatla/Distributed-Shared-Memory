#include "psu_dsm_system.h"
#include "psu_mr.h"
#include "psu_lock.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#define MAX_POINTS 4096

using namespace std;

struct Point {
	float x;
	float y;
	int centroid_id;
};

struct Centroid {
	float x;
	float y;
};

Point points[MAX_POINTS] __attribute__ ((aligned(4096)));
Centroid centroids[512] __attribute__ ((aligned(4096)));
int num_points = 0;
int num_centroids = 0;
int num_workers = 0;

void setup(const char* filename) {
	FILE *fp = fopen(filename, "r");
	int n, c;
	fscanf(fp, "%d", &n);
	fscanf(fp, "%d", &c);
	num_points = n;
	num_centroids = c;
	for(int i = 0; i < n; ++i) {
		fscanf(fp, "%f %f", &points[i].x, &points[i].y);
		points[i].centroid_id = -1;
	}
	for(int i = 0; i < c; ++i) {
		fscanf(fp, "%f %f", &centroids[i].x, &centroids[i].y);
	}
	fclose(fp);
}

void* map_kmeans(void *inpdata, void *opdata) {
	Point *pts = (Point*) inpdata;
	int start, end;
	task_split(num_points, &start, &end);

	for(int i=start; i<end; ++i) {
		float min_dist = __FLT_MAX__;
		for(int j=0; j<num_centroids; ++j) {
			float dx = pts[i].x - centroids[j].x;
			float dy = pts[i].y - centroids[j].y;
			float dist = dx*dx + dy*dy;
			if(dist < min_dist){
				min_dist = dist;
				psu_mutex_lock(1);
				pts[i].centroid_id = j;
				psu_mutex_unlock(1);
			}
		}
	}
	return NULL;
}

void* reduce_kmeans(void *inpdata, void *opdata) {
	Point *pts = (Point*) inpdata;
	Centroid *cts = (Centroid*) opdata;
	int start, end;
	task_split(num_centroids, &start, &end);

	for(int i=start; i<end; ++i) {
		double sumx = 0.0, sumy = 0.0;
		int count = 0;
		for(int j=0; j<num_points; ++j) {
			if(pts[j].centroid_id == i){
				sumx += pts[j].x;
				sumy += pts[j].y;
				count++;
			}
		}
		psu_mutex_lock(1);
		cts[i].x = (float)(sumx / count);
		cts[i].y = (float)(sumy / count);
		printf("Centroid %d: (%f, %f)", i, cts[i].x, cts[i].y);
		psu_mutex_unlock(1);
	}
	return NULL;
}

int main(int argc, char const *argv[])
{
	if(argc < 4){
		printf("Format is ./psu_kmeans <num_processes> <input.txt> <output.txt>\n");
		return 0;
	}

	num_workers = atoi(argv[1]);
	const char *input_file = argv[2];
    const char *output_file = argv[3];

	psu_dsm_register_datasegment(&points, sizeof(points));
	psu_dsm_register_datasegment(&centroids, sizeof(centroids));
	setup(input_file);
	psu_mr_setup(num_workers);

	psu_mr_map(&map_kmeans, &points, &centroids);
	psu_mr_reduce(&reduce_kmeans, &points, &centroids);

	if(get_worker_id() == 0) {
		FILE *fp = fopen(output_file, "w");
		for(int i=0; i<num_centroids; ++i) {
			fprintf(fp, "%f %f\n", centroids[i].x, centroids[i].y);
		}
		fclose(fp);
	} else {
		sleep(60);
	}
	return 0;
}