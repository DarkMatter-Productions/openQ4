// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void OpenQ4_Apple_BlackBoxInit(void);
void OpenQ4_Apple_BlackBoxLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// Async-signal-safe final exit/fault breadcrumb writer (no heap, locks, or Obj-C).
void OpenQ4_Apple_BlackBoxLogExitRaw(int exitCode, const char *reason);
const char *OpenQ4_Apple_BlackBoxPath(void);

#ifdef __cplusplus
}
#endif
