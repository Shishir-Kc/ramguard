// ramguard: when system RAM use passes a threshold, offer to kill the biggest app.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/pidfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

typedef struct {
	int pid, ppid;
	dev_t dev;
	ino_t ino;
	long pages, total;
	char name[32];
} Proc;

static Proc *procs;
static int nprocs, cap, notify;

static int used_percent(void)
{
	long total = 0, avail = -1;
	char line[128];
	FILE *f = fopen("/proc/meminfo", "r");
	if (!f) { perror("/proc/meminfo"); exit(1); }
	while (avail < 0 && fgets(line, sizeof line, f)) {
		sscanf(line, "MemTotal: %ld", &total);
		sscanf(line, "MemAvailable: %ld", &avail);
	}
	fclose(f);
	if (total <= 0 || avail < 0) { fputs("cannot parse /proc/meminfo\n", stderr); exit(1); }
	return (total - avail) * 100 / total;
}

static int read_proc(int pid, Proc *p)
{
	char path[64], buf[512];
	struct stat st;
	long rss, shared;
	FILE *f;

	*p = (Proc){ .pid = pid };
	// Fails for kernel threads and other users' processes, which we could not kill anyway.
	snprintf(path, sizeof path, "/proc/%d/exe", pid);
	if (stat(path, &st)) return 0;
	p->dev = st.st_dev;
	p->ino = st.st_ino;

	snprintf(path, sizeof path, "/proc/%d/statm", pid);
	if (!(f = fopen(path, "r"))) return 0;
	int ok = fscanf(f, "%*d %ld %ld", &rss, &shared) == 2;
	fclose(f);
	if (!ok) return 0;
	// Private memory only: summing shared pages would count them once per process.
	p->pages = rss - shared;

	snprintf(path, sizeof path, "/proc/%d/stat", pid);
	if (!(f = fopen(path, "r"))) return 0;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	// The name may itself contain spaces and parentheses, so find the last ')'.
	char *open = strchr(buf, '('), *close = strrchr(buf, ')');
	if (!open || !close || sscanf(close, ") %*c %d", &p->ppid) != 1) return 0;
	snprintf(p->name, sizeof p->name, "%.*s", (int)(close - open - 1), open + 1);
	for (char *c = p->name; *c; c++)
		if ((unsigned char)*c < 32 || *c == 127) *c = '?';
	return 1;
}

static Proc *find(int pid)
{
	for (int i = 0; i < nprocs; i++)
		if (procs[i].pid == pid) return &procs[i];
	return NULL;
}

// An app is a process plus its descendants running the same executable (browser tabs etc).
static Proc *biggest_app(void)
{
	struct dirent *e;
	DIR *d = opendir("/proc");
	if (!d) { perror("/proc"); exit(1); }
	nprocs = 0;
	while ((e = readdir(d))) {
		int pid = atoi(e->d_name);
		if (pid <= 0) continue;
		if (nprocs == cap) {
			cap = cap ? cap * 2 : 256;
			if (!(procs = realloc(procs, cap * sizeof *procs))) { perror("realloc"); exit(1); }
		}
		nprocs += read_proc(pid, &procs[nprocs]);
	}
	closedir(d);

	for (int i = 0; i < nprocs; i++) {
		Proc *root = &procs[i], *up;
		while ((up = find(root->ppid)) && up->dev == root->dev && up->ino == root->ino)
			root = up;
		root->total += procs[i].pages;
	}
	// Never offer ourselves, or the shell, terminal and session we run in.
	for (Proc *p = find(getpid()); p; p = find(p->ppid))
		p->total = 0;
	// Killing these logs you out or removes the notification you answer with.
	// shortcut: fixed names, make it an option if another desktop needs it
	for (int i = 0; i < nprocs; i++)
		if (!strcmp(procs[i].name, "Hyprland") || !strcmp(procs[i].name, "quickshell"))
			procs[i].total = 0;

	Proc *best = NULL;
	for (int i = 0; i < nprocs; i++)
		if (procs[i].total > (best ? best->total : 0)) best = &procs[i];
	return best;
}

// Returns 1 for the button, 0 for no or dismissed, -1 if nobody answered.
static int confirm_desktop(const char *question, const char *button)
{
	char action[32], answer[16];
	int out[2], status;
	snprintf(action, sizeof action, "kill=%s", button);
	if (pipe(out)) { perror("pipe"); exit(1); }
	pid_t pid = fork();
	if (pid < 0) { perror("fork"); exit(1); }
	if (!pid) {
		dup2(out[1], STDOUT_FILENO);
		close(out[0]);
		close(out[1]);
		// The timeout refreshes stale questions and survives a notification daemon restart.
		// Keep the default app name: Omarchy only shows critical alerts over fullscreen for that.
		execlp("timeout", "timeout", "-s", "INT", "120", "notify-send",
		       "-u", "critical", "-A", action, "-A", "no=Ignore", question, (char *)NULL);
		_exit(127);
	}
	close(out[1]);
	ssize_t n = read(out[0], answer, sizeof answer);
	close(out[0]);
	waitpid(pid, &status, 0);
	if (WIFEXITED(status) && WEXITSTATUS(status) == 124) return -1;
	if (status) { fputs("notify-send failed\n", stderr); exit(1); }
	return n == 5 && !memcmp(answer, "kill\n", 5);
}

static int confirm(const char *question, const char *button)
{
	char line[16];
	if (notify) return confirm_desktop(question, button);
	printf("%s [y/N] \a", question);
	fflush(stdout);
	tcflush(STDIN_FILENO, TCIFLUSH); // keys typed before the question are not an answer
	if (!fgets(line, sizeof line, stdin)) { puts("\nno input, exiting"); exit(0); }
	if (!strchr(line, '\n'))
		for (int c; (c = getchar()) != '\n' && c != EOF;);
	return !strcasecmp(line, "y\n") || !strcasecmp(line, "yes\n");
}

static int send_signal(int fd, int sig)
{
	if (!pidfd_send_signal(fd, sig, NULL, 0) || errno == ESRCH) return 1;
	perror("kill");
	return 0;
}

// Returns 1 to keep asking: the app is gone, or nobody answered.
static int offer_kill(int percent)
{
	int gone = 0;
	char question[128];
	Proc *p = biggest_app();
	if (!p) { printf("RAM at %d%%, but nothing here can be killed\n", percent); return 0; }
	// A pidfd keeps pointing at this process even if its PID is reused while we wait.
	int fd = pidfd_open(p->pid, 0);
	if (fd < 0) return errno == ESRCH;
	struct pollfd pfd = { .fd = fd, .events = POLLIN };

	snprintf(question, sizeof question, "RAM at %d%%. Kill %s (pid %d, %ld MB)?", percent, p->name,
	         p->pid, p->total * (sysconf(_SC_PAGESIZE) / 1024) / 1024);
	int answer = confirm(question, "Kill");
	if (answer == 1 && send_signal(fd, SIGTERM)) {
		if (poll(&pfd, 1, 5000) == 0) {
			snprintf(question, sizeof question,
			         "%s did not close within 5s. Force kill, losing unsaved work?", p->name);
			if (confirm(question, "Force kill") == 1 && send_signal(fd, SIGKILL))
				poll(&pfd, 1, 5000);
		}
		gone = poll(&pfd, 1, 0) > 0;
		puts(gone ? "closed" : "still running");
	}
	close(fd);
	return gone || answer < 0;
}

int main(int argc, char **argv)
{
	char *end;
	if (argc > 1 && !strcmp(argv[1], "-n")) { notify = 1; argc--; argv++; }
	long limit = argc == 2 ? strtol(argv[1], &end, 10) : 0;
	if (limit < 1 || limit > 99 || *end) {
		fputs("usage: ramguard [-n] PERCENT   (1-99, e.g. ramguard 85)\n"
		      "  -n  ask with a desktop notification instead of in the terminal\n", stderr);
		return 2;
	}
	printf("watching: will ask when RAM use reaches %ld%%\n", limit);
	fflush(stdout);

	// After a "no", stay quiet until usage drops below the limit. After a kill, keep going.
	for (int declined = 0;; sleep(1)) {
		int percent = used_percent();
		if (percent < limit) declined = 0;
		else if (!declined) { declined = !offer_kill(percent); fflush(stdout); }
	}
}
