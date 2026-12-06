/* 真 musl 动态链接夹具（P4）——需要自建 loongarch64 musl 工具链。
 *
 * 构建与运行见 docs/真实Linux动态链接-范围与分期.md §3 P4，
 * 端到端门禁见 tools/realbin_musl_gate.py。
 *
 * 该文件不参与 example/qemu_loongarch64/Makefile 的常规镜像构建，
 * 只作为 realbin_musl_gate.py 的源文件被交叉编译成 guest 侧 ELF。
 *
 * 判据（串口读数）：
 *   hello from musl loongarch64, argc=1     ← libc 的 printf 走通
 *   direct write ok                          ← 裸 syscall 走通
 *   exit code 3                              ← 返回值透传
 *   lxstat: enosys=0 efault=0                ← 无未实现/错误翻译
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
    /* 不用 fflush(stdout)：musl 的 stdio.h 把 stdout 展开成隐藏符号
     * __stdout_FILE，该符号不导出（readelf .dynsym 只有 stdout），
     * lazy link 会报 undefined hidden symbol；退出时 libc 自己会 flush。 */
    printf("hello from musl loongarch64, argc=%d\n", argc);
    write_all(1, "direct write ok\n", 16);
    return 3;
}
