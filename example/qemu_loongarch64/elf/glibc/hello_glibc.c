/* 真 glibc 动态链接夹具（P3）——需要龙芯 loongarch64-linux-gnu 交叉工具链。
 *
 * 构建与运行见 docs/真实Linux动态链接-范围与分期.md §3 P3，
 * 与 P4（musl）用的是同一套 ELF 装载路径，两者共用 4 MB 窗口。
 *
 * 该文件不参与 example/qemu_loongarch64/Makefile 的常规镜像构建。
 *
 * 判据（串口读数）：
 *   hello from real loongarch64 linux binary, argc=1   ← glibc printf 走通
 *   direct write ok                                     ← 裸 syscall 走通
 *   exit code 3                                         ← 返回值透传
 *   lxstat: enosys=0 且无 overflow 行                   ← 无未实现/槽表溢出
 */
#include <stdio.h>
#include <unistd.h>

static int write_all(int fd, const char *s, unsigned long n)
{
    unsigned long off = 0;
    while (off < n) {
        long r = write(fd, s + off, n - off);
        if (r <= 0)
            return -1;
        off += (unsigned long)r;
    }
    return 0;
}

int main(int argc, char **argv)
{
    (void)argv;
    printf("hello from real loongarch64 linux binary, argc=%d\n", argc);
    write_all(1, "direct write ok\n", 16);
    return 3;
}
