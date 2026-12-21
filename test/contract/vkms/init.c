// SPDX-License-Identifier: GPL-2.0
/* Copyright (C) 2026 Kuersat Akmaz */
/* init for the vkms check of the contract tests: mounts, runs /contract, powers off */
#include <stdio.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <unistd.h>
int main(void)
{
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);
	setenv("CONTRACT_DRIVER", "vkms", 1);
	pid_t p = fork();
	if (p == 0) { execl("/contract", "contract", (char *)NULL); _exit(127); }
	int st; waitpid(p, &st, 0);
	printf("CONTRACT-EXIT %d\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
	fflush(stdout); sync();
	reboot(RB_POWER_OFF);
	return 0;
}
