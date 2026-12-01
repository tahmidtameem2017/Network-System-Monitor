#include "health.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig){
    (void)sig;
    g_stop = 1;
}

int main(int argc, char **argv){
	if(argc < 2|| argc > 4){
		fprintf(stderr, "usage: %s <output_dir> [interval_sec] [disk_path]\n", argv[0]);
		return -1;
	}

	const char *dir = argv[1];
	int interval = 2;
	const char *disk = "/";
	if(argc>= 3){
		char *end = NULL;
		interval = (int)strtol(argv[2], &end, 10);
		if(end == argv[2] || *end != '\0'|| interval < 1 ||interval >3600){
			fprintf(stderr, "bad interval: %s\n", argv[2]);
				return -1;
		}
	}
	if(argc == 4) disk = argv[3];

	struct stat st;
	if(stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)){
		fprintf(stderr, "not directory: %s\n", dir);
		return -1;
	}
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	cpu_times_t prev;
	if(health_read_cpu_times(&prev) != 0){
		perror("read /proc/stat");
		return 1;
	}
	struct timespec ts = {0, 200*1000*1000};
	nanosleep(&ts, NULL);

	while(!g_stop){
		health_t h;
		if(health_collect(&h, &prev, disk) != 0) fprintf(stderr, "collect failed\n");
		else if(health_write_atomic(dir, &h) != 0) perror("write health.txt");
		int left = interval;
		while(left > 0 && !g_stop) left = (int)sleep((unsigned int)left);
	}
    
	char stale_tmp[4096];
	if(snprintf(stale_tmp, sizeof(stale_tmp), "%s/.%s.tmp.%d", dir, HEALTH_FILE_NAME, (int)getpid()) <(int) sizeof(stale_tmp)) unlink(stale_tmp);
	return 0;
}
