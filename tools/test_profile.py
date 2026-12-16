#!/usr/bin/env python3
"""Check the sampler on the host: children, recursion, slow frames, spikes and longjmp."""
import pathlib
import re
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HARNESS = r'''
#include "profile.h"
#include <setjmp.h>
#include <time.h>
static jmp_buf trap;
static void wait_us(long us) { struct timespec t = {0, us * 1000}; nanosleep(&t, 0); }
static void child(int n) { PROFILE_SCOPE(2); if (n) child(n - 1); else wait_us(4000); }
static void root(void) { PROFILE_SCOPE(1); child(3); wait_us(2000); }
static void trapped(void) { PROFILE_SCOPE(3); wait_us(3000); longjmp(trap, 1); }
int main(int argc, char **argv) {
    if (!profile_start()) return 1;
    for (int i = 0; i < 10; i++) { profile_begin(); root(); profile_end(6500); }
    profile_begin(); { PROFILE_SCOPE(1); wait_us(30000); } profile_end(30000);
    profile_begin(); { PROFILE_SCOPE(3); wait_us(20000); } profile_end(45000);
    profile_begin(); if (!setjmp(trap)) trapped(); profile_end(3500);
    if (atomic_load(&profile_top) || atomic_load(&profile_overflow)) return 2;
    profile_stop(); profile_write(argv[1]);
    return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix="pes6-profile-") as temp:
        tmp = pathlib.Path(temp)
        (tmp / "profile_meta.h").write_text(
            '{0,0,"host","native"},\n{1,0,"resident","root"},\n'
            '{2,17,"game","child"},\n{3,0,"resident","trapped"},\n')
        (tmp / "test.c").write_text(HARNESS)
        subprocess.run(["cc", "-std=gnu11", "-O2", "-pthread", f"-I{tmp}", f"-I{ROOT / 'vita/live'}",
                        str(tmp / "test.c"), str(ROOT / "vita/live/profile.c"), "-o", str(tmp / "test")], check=True)
        subprocess.run([str(tmp / "test"), str(tmp / "report.txt")], check=True)
        text = (tmp / "report.txt").read_text()
        assert "normal (<=25 ms): 11" in text and "slow (25-40 ms): 1" in text and "spikes (>40 ms): 1" in text, text
        normal, slow = text.split("Frames slow")
        slow, peak = slow.split("Frames spikes")
        incl, own = normal.split("Top 60 self time")
        def percent(section, name):
            return float(re.search(rf" {name} \d+ ([\d.]+)%", section)[1])
        assert 70 < percent(incl, "root") <= 100, text
        assert 35 < percent(incl, "child") < 80, text  # Recursion must not yield 4x.
        assert 35 < percent(own, "child") < 80, text
        assert percent(slow, "root") > 90, text
        assert percent(peak, "trapped") > 90 and " root " not in peak, text
        assert "trapped" in own, text
        print("Host profile: children, recursion without double counting, three-class classification and longjmp recovery passed")


if __name__ == "__main__":
    main()
