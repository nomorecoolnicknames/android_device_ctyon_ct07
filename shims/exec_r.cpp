// libshim_ct07_exec: android_fork_execvp_ext() for the stock md_ctrl and
// resize_ext4. Android 11 renamed it to logwrap_fork_execvp() and dropped the
// options array (data for the child's stdin, capture of its output).
#define LOG_TAG "libshim_ct07"

#include <errno.h>
#include <log/log.h>
#include <logwrap/logwrap.h>

extern "C" int android_fork_execvp_ext(int argc, char* argv[], int* status, bool ignore_int_quit,
                                       int log_target, bool abbreviated, char* file_path,
                                       const void* /* opts */, size_t opts_len) {
  if (opts_len != 0) {
    ALOGE("android_fork_execvp_ext: options are not supported");
    errno = EINVAL;
    return -1;
  }
  return logwrap_fork_execvp(argc, argv, status, ignore_int_quit, log_target, abbreviated,
                             file_path);
}
