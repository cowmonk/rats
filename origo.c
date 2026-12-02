/* origo: PID 1 - minimal init */

#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NOXDEV (MS_NODEV | MS_NOEXEC | MS_NOSUID)

struct Mount {
	const char *src;
	const char *dir;
	const char *type;
	unsigned long flags;
};

/* kernel vfs, mounted in order */
static const struct Mount mounts[] = {
	{ "proc",     "/proc",    "proc",     NOXDEV | MS_RELATIME },
	{ "sysfs",    "/sys",     "sysfs",    NOXDEV | MS_RELATIME },
	{ "devtmpfs", "/dev",     "devtmpfs", 0 },
	{ "devpts",   "/dev/pts", "devpts",   MS_NOEXEC | MS_NOSUID | MS_RELATIME },
	{ "tmpfs",    "/dev/shm", "tmpfs",    NOXDEV },
};

static sigset_t set;
static pid_t serva;
static char *const servacmd[] = { "serva", NULL };

static void
msleep(long ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = ms % 1000 * 1000000L;
	while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
		;
}

/* a failed fork must not take PID 1 down with it: warn and return -1 */
static pid_t
spawn(char *const argv[])
{
	pid_t pid;

	if ((pid = fork()) < 0) {
		weprintf("fork:");
		return -1;
	}
	if (pid == 0) {
		sigprocmask(SIG_UNBLOCK, &set, NULL);
		setsid();
		execvp(argv[0], argv);
		weprintf("execvp %s:", argv[0]);
		_exit(127);
	}
	return pid;
}

/* run script at path, or an interactive shell if path is NULL, and wait */
static void
runsh(const char *path)
{
	char *argv[] = { "/bin/sh", (char *)path, NULL };
	pid_t pid;

	if (path && access(path, F_OK) < 0)
		return;
	if ((pid = spawn(argv)) > 0)
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;
}

/* SIGTERM serva, SIGKILL it after 4s, give up waiting after 5s */
static void
stopserva(void)
{
	int i;

	if (serva <= 0)
		return;
	kill(serva, SIGTERM);
	for (i = 0; i < 50 && waitpid(serva, NULL, WNOHANG) == 0; i++) {
		if (i == 40)
			kill(serva, SIGKILL);
		msleep(100);
	}
	serva = 0;
}

/* kill(-1, ...) skips PID 1 */
static void
killall(void)
{
	kill(-1, SIGTERM);
	msleep(500);
	kill(-1, SIGKILL);
}

static void
reap(void)
{
	pid_t pid;

	while ((pid = waitpid(-1, NULL, WNOHANG)) > 0)
		if (pid == serva)
			serva = spawn(servacmd);
}

static void
halt(int how)
{
	stopserva();
	runsh("/etc/rc.shutdown");
	killall();
	if (mount(NULL, "/", NULL, MS_REMOUNT | MS_RDONLY, NULL) < 0)
		weprintf("remount / read-only:");
	sync();
	reboot(how);
	eprintf("reboot:");
}

static void
single(void)
{
	stopserva();
	killall();
	reap();
	runsh(access("/etc/rc.single", F_OK) < 0 ? NULL : "/etc/rc.single");
	serva = spawn(servacmd);
}

int
main(void)
{
	size_t i;
	int fd, sig;

	if (getpid() != 1)
		eprintf("must be run as PID 1\n");

	if ((fd = open("/dev/console", O_RDWR)) >= 0) {
		dup2(fd, STDIN_FILENO);
		dup2(fd, STDOUT_FILENO);
		dup2(fd, STDERR_FILENO);
		if (fd > STDERR_FILENO)
			close(fd);
	}

	/* everything is handled synchronously through sigwait */
	sigfillset(&set);
	sigprocmask(SIG_BLOCK, &set, NULL);

	setenv("PATH", "/sbin:/bin:/usr/sbin:/usr/bin", 1);

	for (i = 0; i < LEN(mounts); i++) {
		mkdir(mounts[i].dir, 0755);
		if (mount(mounts[i].src, mounts[i].dir, mounts[i].type,
		          mounts[i].flags, NULL) < 0)
			weprintf("mount %s:", mounts[i].dir);
	}

	runsh("/etc/rc.boot");
	serva = spawn(servacmd);

	for (;;) {
		if (sigwait(&set, &sig) != 0)
			continue;
		switch (sig) {
		case SIGCHLD:
			reap();
			break;
		case SIGINT:
		case SIGUSR2:
			halt(RB_AUTOBOOT);
			break;
		case SIGUSR1:
			halt(RB_POWER_OFF);
			break;
		case SIGTERM:
			single();
			break;
		}
	}
	return 0;
}
