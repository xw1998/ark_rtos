# ark_tcp integration (a second TCP/IP stack)

**[简体中文](ark_tcp协议栈接入.md) | English([ark_tcp协议栈接入.en.md](ark_tcp协议栈接入.en.md))**

This is a condensed English edition. The Chinese page is normative and carries
the numbers and the judgements; no new claims or readings are added here.

## 1. What it is

[ark_tcp](https://gitee.com/xw19981010/ark_tcp) is vendored into
`kernelsrc/components/ark_tcp/` as a **second** TCP/IP stack, side by side with
the existing lwIP port. Both sit on the same NIC contract
(`kernelsrc/include/arkrtos_net_dev.h`); both default to off; they are selected
by their own switches and must not be enabled together **on a board with a real
NIC** (that case is a hard `#error` in `arkrtos_features.h`; without a NIC both
stacks only run over loopback, which the host gate relies on to run each tier
separately).

| | lwIP (`ARKRTOS_USE_LWIP`) | ark_tcp (`ARKRTOS_USE_ARK_TCP`) |
|---|---|---|
| Source | upstream lwIP + this repo's netif layer | in-repo stack, whole `src/` vendored |
| Glue | `components/lwip/port/lwip_netif_link.c` | `components/ark_tcp/arkrtcp_glue.c` |
| Default | off | off |
| Evidence | QEMU virtio pcap gate passes | host full-stack self-test **and QEMU virtio pcap gate pass** (no real board yet) |

## 2. How to enable

`config/kconfig/Kconfig.features` gets a menu with four symbols:
`ARKRTOS_USE_ARK_TCP` (default n), `ARKRTOS_ARK_TCP_SHELL` (default y),
`ARKRTOS_ARK_TCP_TICK_MS` (default 1, range 1..50),
`ARKRTOS_ARK_TCP_PRIO` (default 8). `arkrtos_features.h` carries `#ifndef`
defaults so an old project without a regenerated autoconf still compiles.
After editing Kconfig, regenerate `kernelsrc/include/arkrtos_autoconf.h` with
`tools/kconfig/genconfig.py`, or the `config-generated` check goes red.

## 3. Layout

* `include/` (68 headers), `src/` (75 sources), `port/arktcp_port_arkrtos.c`,
  `LICENSE`, `VENDOR.md` — **owned by the ark_tcp repo**, only ever written by
  `tools/sync_ark_tcp.py`.
* `arkrtos_arktcp.h`, `arkrtcp_glue.c`, `arkrtos_arktcp.c` — **owned by this
  repo** and exempted in the sync script's `KERNEL_OWNED` set; without that
  exemption `--apply` deletes them as "removed upstream" (this happened once).
* `kernelsrc/tests/test_arktcp_host.c` + `tools/arktcp_gate.py` — host gate.

Copy instead of submodule, for the same reason as ark_vm: `VENDOR.md` records the
source commit and `--check` is the only drift criterion.

## 4. Pumping model

One context, one task. `arkrtos_arktcp_poll()` drains up to
`ARKRTOS_ARK_TCP_POLL_BUDGET` (16) frames from the NIC, copies each into an
ark_tcp pbuf and calls `arktcp_netif_input()`, then `arktcp_poll()` and
`arktcp_tmr()`. Outbound, `linkoutput` flattens the pbuf chain and calls
`arkrtos_net_dev_tx()`; returning `OK` means the driver consumed the frame (this
layer frees it), returning `ERR_MEM`/`WOULDBLOCK`/`IF` means **do not free** — the
stack's tx queue retries it.

## 5. Pitfalls found

* **`arktcp_pbuf_alloc_ram()` then `append()` copies zero bytes.**
  `alloc_ram(len)` already sets `tot_len/len/size = len`, so `space == 0` and
  `append()` returns success having copied nothing — the buffer holds junk while
  packet counters look fine. Receive paths must use `arktcp_pbuf_copy_to(p, 0,
  buf, len)`; send paths use `arktcp_pbuf_totlen()` +
  `arktcp_pbuf_copy_partial()`. The pcap case in upstream
  `test/test_netif_extra.c` had the same misuse and counted only packets, so it
  never noticed; it now uses `copy_to()` and asserts the copied byte count.
  `test/test_ppp.c` looks similar but actually `memcpy`s into `p->payload` and
  sets `len` by hand, which is correct, so it was not touched.
* **`arktcp_http.c` was missing `#include "arktcp_dns.h"`.** GCC 14+ turns the
  implicit declaration into a hard error; fixed in the source repo and pushed.
* **IP header checksum assertion**: the sum over all 20 header bytes including
  the checksum field must be zero; reading the field itself and expecting 0 is
  wrong.
* **`format` gate F3 (no EOF newline)**: the first full run was 140 passed /
  1 failed and the only red was `format` on
  `kernelsrc/components/ark_tcp/{include/arktcp/arktcp_6lowpan.h,src/net/arktcp_6lowpan.c}`.
  The sync script normalises EOLs but does not add a missing trailing newline, so
  it came straight from the source repo. Fixed upstream
  (`2d1085e`), then `--apply` + `--check` and `VENDOR.md` follows the new source
  commit — never patch the vendored copy alone, or `--check` stays drifted.

## 6. Host gate readings

`tools/arktcp_gate.py` (checks `arktcp-host` and `arktcp-sync` in `ci_gate.py`)
links the **real stack** against a **fake NIC** and runs 47 assertions: init
failure/-1 and idempotence, ARP reply fields, ICMP echo reply with both checksums,
UDP bind + callback reply, TCP listen + SYN → SYN|ACK with `ack = seq + 1`, and
two drop cases (non-IP ethertype, echo addressed to somebody else — judged on "no
echo reply", because `ARKTCP_CFG_IP_FORWARD` defaults to 1 and forwarding a packet
legitimately emits an ARP request). Plus `OFF IS OFF`: with
`-DARKRTOS_USE_ARK_TCP=0` both glue translation units must compile to empty
objects (verified with `nm`).

Not covered: a real NIC, timing, whether the board Makefile compiles these two
units, and two stacks on one board.

### 6.1 QEMU board tier (`tools/arktcp_qemu_gate.py`)

The `arktcp-qemu` check closes the board-level gap on QEMU loongarch64 virt with
**real virtio-net**, judging on the `filter-dump` pcap (10 criteria): four static
assertions (default-off / Kconfig / features guard / Makefile branch); a `clean`
rebuild with `-DARKRTOS_USE_ARK_TCP=1 -DARKRTOS_USE_NET_VIRTIO=1
-DARKRTOS_ARKTCP_DEMO=1`; serial readings (`netif up: virtio-net ip
10.0.2.15/24 gw 10.0.2.2`, `mac 52:54:00:12:34:56`, `ping: 3/3 ok`, `stats tx=4
rx=4 last_len=32`, `demo: done`); per-frame pcap checks (ARP request/reply +
3× echo request/reply, all with the right MAC / ICMP id=16722 / seq / 32-byte
payload); and a `-net none` anti-false-green plus ten mutation self-checks. The
demo (`example/qemu_loongarch64/arktcp_demo.c`) drives `arkrtos_arktcp_init()`
and pumps frames in its own loop (ark_tcp is single-context) — it does not call
`arkrtos_arktcp_start()`. Its stack is 8 KB because ARP/IPv6 parsing keeps locals
on the stack.

## 7. Open items

* ~~QEMU board tier~~ (**done 2026-12-11**): `tools/arktcp_qemu_gate.py`
  (`arktcp-qemu`, exclusive lane) — see 6.1. Note `drvnet.c` was **not** touched:
  it only knows the `arkrtos_net_dev.h` contract; the change is on the dependency
  side (`Kconfig.net` relaxes `ARKRTOS_USE_NET_VIRTIO` to `LWIP || ARK_TCP`, and
  `features.h` no longer force-raises lwIP once ark_tcp is chosen).
* ~~Mutual exclusion of the two stacks on one board~~ (**done 2026-12-11**): a
  single `#error` in `arkrtos_features.h` fails the build when both stacks share
  `ARKRTOS_USE_NET_VIRTIO`; without a NIC it is not triggered.
* No board (L3) reading.
* ~~ark_vm drift~~ (**corrected 2026-12-11: that was a misreading**). The local
  `ark_vm` clone sat at 0.1.0 only because it had never been fetched; the remote
  `origin/master` was already at 0.4.0 (`ee7bba4`) with the full history, and
  0.2.2 (`6356d39`) is still there — its `dist/arkvm_amalgam.{h,c}` are
  byte-identical (after line-ending normalisation) to the copy vendored here.
  The kernel copy has since been upgraded to 0.4.0 through `sync_arkvm.py
  --apply`; no reverse rebuild was or is needed.
* ~~`make test` does not run on this machine~~ (**fixed 2026-12-11**). The
  symptom was `cc1` writing its temporary `.s` into `C:\Windows`; the cause was
  how it was invoked — `mingw32/bin` missing from `PATH` (`cc1.exe` needs the
  DLLs next to it, and when it fails to start gcc exits rc=1 quietly with a
  misleading temp-file message) plus a `TMP` that was not a writable MSYS path.
  From MSYS2 bash with `mingw32/bin:usr/bin` first on `PATH` and
  `TMP/TEMP/TMPDIR` pointed at `/d/AItools/tmp`, `make -j8` reports **46506
  checks / 0 failures**; the recipe is now in the ark_tcp repo README.
