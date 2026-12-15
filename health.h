#ifndef HEALTH_H
#define HEALTH_H

#define HEALTH_FILE_NAME "health.txt"
#define HEALTH_MAX_TEXT  512

typedef struct{
	double ts;            /* wall-clock sample time (epoch seconds) */
	double mono_s;        /* CLOCK_MONOTONIC seconds (remote uptime) */
	double cpu_pct;
	double mem_total_kb;
	double mem_avail_kb;
	double mem_free_kb;   /* MemFree */
	float mem_used_pct;
	double disk_total_kb;
	double disk_free_kb;
	float disk_used_pct;
	int tcp_open;
}health_t;

typedef struct{
	double idle;
	double total;
}cpu_times_t;

int health_read_cpu_times(cpu_times_t *out);
double health_cpu_pct(const cpu_times_t *prev, const cpu_times_t *cur);
int health_read_mem(double *total_kb, double *avail_kb, double *free_kb);
int health_read_disk(const char *path, double *total_kb, double *free_kb);
int health_read_tcp_open(int *open_conns);
int health_collect(health_t *h, cpu_times_t *prev, const char *disk_path);
int health_format(const health_t *h, char *buf, int buflen);
int health_parse(const char *text, health_t *h);
int health_write_atomic(const char *dir, const health_t *h);

#endif
