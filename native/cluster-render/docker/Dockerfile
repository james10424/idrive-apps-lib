# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Robert Nisipeanu

# Build and test userland matching the head unit: Ubuntu 18.04 amd64 has
# gcc 7.5 / libstdc++ 6.0.24 and glibc 2.27, the versions the unit's
# libvsomeip3 3.1.34 and libramses 19.0.14 were built against. Pinned to the
# amd64 manifest.
FROM ubuntu:18.04@sha256:dca176c9663a7ba4c1f0e710986f5a25e672842963d95b960191e2d9f7185ebe
# The Ubuntu archive is slow or refuses connections at times, and apt-get
# update can succeed with index files missing.
RUN for i in 1 2 3 4 5 6; do \
      apt-get update -q \
      && DEBIAN_FRONTEND=noninteractive apt-get install -y -q --no-install-recommends \
           g++ make binutils python3 python3-pyelftools \
      && break; \
      [ "$i" = 6 ] && exit 1; sleep 30; \
    done \
 && rm -rf /var/lib/apt/lists/*

# Preload matching the iDrive 7 head unit's libstdc++.so.6, whose
# std::condition_variable constructor configures CLOCK_MONOTONIC on its
# pthread_cond_t. Loaded by x86 test runs so any std::condition_variable timed
# wait compiled against Ubuntu 18.04's CLOCK_REALTIME <condition_variable>
# header fails in tests instead of blocking for decades on the unit.
RUN printf '%s\n' \
      '#include <pthread.h>' \
      'static void init_monotonic(void *cv) {' \
      '    pthread_condattr_t attr;' \
      '    pthread_condattr_init(&attr);' \
      '    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);' \
      '    pthread_cond_init((pthread_cond_t *)cv, &attr);' \
      '    pthread_condattr_destroy(&attr);' \
      '}' \
      'void _ZNSt18condition_variableC1Ev(void *cv) { init_monotonic(cv); }' \
      'void _ZNSt18condition_variableC2Ev(void *cv) { init_monotonic(cv); }' \
      > /tmp/unit_cv_monotonic.c \
 && printf 'GLIBCXX_3.4.11 {\n  global: _ZNSt18condition_variableC1Ev; _ZNSt18condition_variableC2Ev;\n  local: *;\n};\n' \
      > /tmp/unit_cv_monotonic.map \
 && gcc -O2 -shared -fPIC -Wl,--version-script=/tmp/unit_cv_monotonic.map \
      /tmp/unit_cv_monotonic.c -o /usr/local/lib/libunit_cv_monotonic.so -lpthread \
 && rm -f /tmp/unit_cv_monotonic.c /tmp/unit_cv_monotonic.map
