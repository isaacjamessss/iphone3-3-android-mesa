/* slate-helper -- setuid root, inside SlateBoot.app.  The app runs as mobile;
 * kloader needs root.  Only fixed actions, no arguments passed through. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

static int have(const char *p) { struct stat st; return stat(p, &st) == 0 && st.st_size > 0; }

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    if (!strcmp(argv[1], "check")) {       /* what is installed: one line each */
        printf("kernel %d\n", have("/kernelcache") && have("/ramdisk") && have("/devicetree"));
        printf("ibec %d\n", have("/var/root/ip4/iBEC.upgrade") && have("/var/root/ip4/kloader"));
        printf("slate %d\n", have("/usr/bin/ip4boot"));
        printf("linux %d\n", have("/linuxkernel") && have("/linuxrd") && have("/var/root/ip4/iBEC.linux"));
        return 0;
    }
    if (strcmp(argv[1], "boot") && strcmp(argv[1], "linux")) return 2;
    const char *mode = strcmp(argv[1], "linux") ? "boot" : "linux";
    if (setgid(0) || setuid(0)) { perror("setuid (helper not setuid root?)"); return 1; }
    /* its own session, so kloader outlives the app when SpringBoard kills it */
    pid_t p = fork();
    if (p < 0) return 1;
    if (p == 0) {
        setsid();
        execl("/bin/sh", "sh", "/usr/bin/ip4boot", mode, (char *)0);
        _exit(127);
    }
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}
