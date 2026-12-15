#include "health.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

int health_read_cpu_times(cpu_times_t *out){
	FILE *f = fopen("/proc/stat", "r");
	if(f == NULL) return -1;

	double v[8] = {0.0};
	int n = fscanf(f, "cpu %lf %lf %lf %lf %lf %lf %lf %lf", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
	fclose(f);
	if(n < 4) return -1;

	double total = 0.0;
	for(int i = 0; i <8; i++) total += v[i];
	out->idle  = v[3]+v[4];
	out->total = total;
	return 0;
}

double health_cpu_pct(const cpu_times_t *prev, const cpu_times_t *cur){
	if(cur->total <= prev->total ||cur->idle < prev->idle) return 0.0;
	double dt = cur->total-prev->total;
	double di = cur->idle-prev->idle;
	if(di > dt) return 0.0;
	return 100.0 *(dt-di)/dt;
}

int health_read_mem(double *total_kb, double *avail_kb, double *free_kb){
	FILE *f = fopen("/proc/meminfo", "r");
	if(f == NULL) return -1;

	char line[256];
	int got = 0;
	double val = 0.0;
	while(fgets(line, (int)sizeof(line), f) != NULL){
		if(sscanf(line, "MemTotal: %lf kb", &val) == 1){
			*total_kb = val;
			got |= 1;
		}
		else if(sscanf(line, "MemFree: %lf kb", &val) == 1){
			*free_kb = val;
			got |= 2;
		}
		else if(sscanf(line, "MemAvailable: %lf kb", &val) == 1){
			*avail_kb = val;
			got |= 4;
		}
		if(got == 7) break;
	}
	fclose(f);
	return got == 7 ? 0 : -1;
}

int health_read_disk(const char *path, double *total_kb, double *free_kb){
	struct statvfs s;
	if(statvfs(path, &s) != 0) return -1;
	*total_kb =(double)s.f_blocks*(double)s.f_frsize/1024.0;
	*free_kb  = (double)s.f_bavail*(double)s.f_frsize/1024.0;
	return 0;
}

static int count_established(const char *file, int *count){
	*count = 0;
	FILE *f = fopen(file, "r");
	if(f == NULL) return -1;
	
	char line[512];
	if(fgets(line, (int)sizeof(line), f) == NULL){
		fclose(f);
		return -1;
	}
	while(fgets(line, (int)sizeof(line), f) != NULL){
		char st[8];
		if(sscanf(line, "%*s %*s %*s %7s", st) == 1 && strcmp(st, "01") == 0) (*count)++;
	}
	fclose(f);
	return 0;
}

int health_read_tcp_open(int *open_conns){
	int c4 = 0;
	int c6 = 0;
	int r4 = count_established("/proc/net/tcp", &c4);
	int r6 = count_established("/proc/net/tcp6", &c6);
	if(r4 != 0&& r6 !=0) return -1;
	*open_conns = (r4 == 0 ? c4 : 0) + (r6 == 0 ? c6 : 0);
	return 0;
}

static float used_pct(double total, double avail){
	if(total <= 0.0 || avail> total)
	return 0.0f;
	return (float)(100.0*(total-avail)/total);
}

int health_collect(health_t *h, cpu_times_t *prev, const char *disk_path){
	memset(h, 0, sizeof(*h));
	h->ts = (double)time(NULL);
	struct timespec mono;
	if(clock_gettime(CLOCK_MONOTONIC, &mono) != 0) return -1;
	h->mono_s = (double)mono.tv_sec + (double)mono.tv_nsec / 1e9;
	cpu_times_t cur;
	if(health_read_cpu_times(&cur) != 0) return -1;
	h->cpu_pct = health_cpu_pct(prev, &cur);
	*prev = cur;
	if(health_read_mem(&h->mem_total_kb, &h->mem_avail_kb, &h->mem_free_kb) != 0) return -1;
	h->mem_used_pct = used_pct(h->mem_total_kb, h->mem_avail_kb);
	if(health_read_disk(disk_path, &h->disk_total_kb, &h->disk_free_kb) != 0) return -1;
	h->disk_used_pct = used_pct(h->disk_total_kb, h->disk_free_kb);
	if(health_read_tcp_open(&h->tcp_open) != 0) return -1;
	return 0;
}

int health_format(const health_t *h, char *buf, int buflen){
	if(buflen <= 0) return -1;
	int n = snprintf(buf, (size_t)buflen, "ts=%.0f\nmono_s=%.3f\ncpu_pct=%.2f\nmem_total_kb=%.0f\nmem_avail_kb=%.0f\nmem_free_kb=%.0f\nmem_used_pct=%.2f\ndisk_total_kb=%.0f\ndisk_free_kb=%.0f\ndisk_used_pct=%.2f\ntcp_open=%d\n", h->ts, h->mono_s, h->cpu_pct, h->mem_total_kb, h->mem_avail_kb, h->mem_free_kb, (double)h->mem_used_pct, h->disk_total_kb, h->disk_free_kb, (double)h->disk_used_pct, h->tcp_open);
	if(n < 0 || n>= buflen) return -1;
	return n;
}

int health_parse(const char *text, health_t *h){
	memset(h, 0,sizeof(*h));
	int seen = 0;
	const char *p = text;
	
	while(*p != '\0'){
		char key[32];
		char val[64];
		int len = 0;
		if(sscanf(p, "%31[^=\n]=%63[^\n]%n", key, val, &len) == 2){
			if(strcmp(key, "ts") == 0){h->ts = strtod(val, NULL); seen++;}
			else if(strcmp(key, "mono_s") == 0){h->mono_s = strtod(val, NULL); seen++;}
			else if(strcmp(key, "cpu_pct") == 0){h->cpu_pct = strtod(val, NULL); seen++;}
			else if(strcmp(key, "mem_total_kb") == 0){h->mem_total_kb = strtod(val, NULL); seen++;}
			else if(strcmp(key, "mem_avail_kb") == 0){h->mem_avail_kb = strtod(val, NULL); seen++;}
			else if(strcmp(key, "mem_free_kb") == 0){h->mem_free_kb = strtod(val, NULL); seen++;}
			else if(strcmp(key, "mem_used_pct") == 0){h->mem_used_pct = strtof(val, NULL); seen++;}
			else if(strcmp(key, "disk_total_kb") == 0){h->disk_total_kb = strtod(val, NULL); seen++;}
			else if(strcmp(key, "disk_free_kb") == 0){h->disk_free_kb = strtod(val, NULL); seen++;}
			else if(strcmp(key, "disk_used_pct") == 0){h->disk_used_pct = strtof(val, NULL); seen++;}
			else if(strcmp(key, "tcp_open") == 0){h->tcp_open = (int)strtol(val, NULL, 10); seen++;}
			p += len;
		}
		const char *nl = strchr(p, '\n');
		if(nl == NULL)  break;
		p = nl + 1;
	}
	/* mono_s and mem_free_kb are newer keys; accept older health files too. */
	return seen >= 9 ? 0 : -1;
}

int health_write_atomic(const char *dir, const health_t *h){
	char text[HEALTH_MAX_TEXT];
	int len = health_format(h, text, (int)sizeof(text));
	if(len < 0) return -1;

	char path[4096];
	char tmp[4096];
	int pid = (int)getpid();
	if(snprintf(path, sizeof(path), "%s/%s", dir, HEALTH_FILE_NAME) >= (int)sizeof(path)) return -1;
	if(snprintf(tmp, sizeof(tmp), "%s/.%s.tmp.%d", dir, HEALTH_FILE_NAME, pid) >= (int)sizeof(tmp)) return -1;

	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if(fd < 0) return -1;

	const char *p = text;
	int left = len;
	while(left> 0){
		ssize_t w = write(fd, p, (size_t)left);
		if(w < 0){
			if(errno == EINTR) continue;
			close(fd);
			unlink(tmp);
			return -1;
		}
		p += (int)w;
		left -= (int)w;
	}
	if(fsync(fd) != 0){
		close(fd);
		unlink(tmp);
		return -1;
	}
	if(close(fd) != 0){
		unlink(tmp);
		return -1;
	}
	if(rename(tmp, path) != 0){
		unlink(tmp);
		return -1;
	}
	return 0;
}
