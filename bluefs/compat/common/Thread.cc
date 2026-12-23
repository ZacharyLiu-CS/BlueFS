//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// Threads for the BlueFS port: Ceph's Thread interface on POSIX threads.

// The pragmas keep it warning-free under RocksDB's warning flags:
// -Wshadow for constructor parameters named like the members they initialise,
// -Wdeprecated-copy for a Ceph type with a copy constructor but no copy
// assignment, -Wunused-parameter for the parameters an interface defines
// that are not used here, and -Wimplicit-fallthrough for switch statements
// that deliberately fall through.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wdeprecated-copy"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif

#include "Thread.h"

#include <sched.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

pid_t ceph_gettid() { return static_cast<pid_t>(::syscall(SYS_gettid)); }

void ceph_pthread_setname(const char* name) { ::prctl(PR_SET_NAME, name, 0, 0, 0); }

Thread::Thread() : thread_id(0), pid(0), cpuid(-1), thread_name() {}

Thread::~Thread() = default;

void* Thread::entry_wrapper() {
  pid = ceph_gettid();
  return entry();
}

void* Thread::_entry_func(void* arg) { return static_cast<Thread*>(arg)->entry_wrapper(); }

const pthread_t& Thread::get_thread_id() const { return thread_id; }

bool Thread::is_started() const { return thread_id != 0; }

bool Thread::am_self() const { return pthread_equal(pthread_self(), thread_id) != 0; }

int Thread::kill(int signal) { return pthread_kill(thread_id, signal); }

int Thread::try_create(size_t stacksize) {
  pthread_attr_t thread_attr;
  int r = pthread_attr_init(&thread_attr);
  ceph_assert(r == 0);
  if (stacksize) {
    r = pthread_attr_setstacksize(&thread_attr, stacksize);
    ceph_assert(r == 0);
  }
  r = pthread_create(&thread_id, &thread_attr, _entry_func, this);
  pthread_attr_destroy(&thread_attr);
  return r;
}

void Thread::create(const char* name, size_t stacksize) {
  ceph_assert(strlen(name) < 16);
  thread_name = name;
  int r = try_create(stacksize);
  ceph_assert(r == 0);
}

int Thread::join(void** prval) {
  void* rval = nullptr;
  const int r = pthread_join(thread_id, &rval);
  thread_id = 0;
  if (prval) {
    *prval = rval;
  }
  return r;
}

int Thread::detach() {
  const int r = pthread_detach(thread_id);
  thread_id = 0;
  return r;
}

int Thread::set_affinity(int cpuid) {
  this->cpuid = cpuid;
  return 0;
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
