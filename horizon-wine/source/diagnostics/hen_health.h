#pragma once
#include <stddef.h>

void hen_health_start(const char *destination_file);
int hen_health_stop(void);
void hen_health_format(char *line, size_t capacity);
void hen_health_input(unsigned int connected, unsigned int chord);
void hen_health_phase(unsigned int phase);
void hen_health_flusher(unsigned int stage);
