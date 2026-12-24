# What a command's kill() reaches. Run by run_cli_test.sh inside the sandbox.
import ctypes, os

libc = ctypes.CDLL(None, use_errno=True)


def kill(target, sig=0):
    return "sent" if libc.kill(target, sig) == 0 else os.strerror(ctypes.get_errno())


print("one:", kill(1, 9))
print("everyone:", kill(-1, 9))
print("lowest:", kill(-2**31, 9))
reach = {n for n in range(2, 400) if kill(n) == "sent"} | {n for n in range(2, 400) if kill(-n) == "sent"}
print("in reach is what /proc lists:", reach == {int(p) for p in os.listdir("/proc") if p.isdigit()} - {1})
libc.prctl(4, 0)  # PR_SET_DUMPABLE: now jibe needs its capability to see who asks
print("not dumpable:", libc.kill(os.getpid(), 0))
