#ifndef P0_E2E_WAIT_H
#define P0_E2E_WAIT_H

#include <windows.h>
#include <stdbool.h>

static inline DWORD e2e_profile_ms(bool ci, bool sanitized)
{
	if (sanitized) {
		return 60000;
	}
	return ci ? 30000 : 15000;
}

static inline bool e2e_sanitized(void)
{
#ifdef WF_E2E_SANITIZED
	return true;
#else
	return GetEnvironmentVariableW(L"PIERO_E2E_SANITIZED", NULL, 0) != 0;
#endif
}

static inline DWORD e2e_default_wait_ms(void)
{
	return e2e_profile_ms(
	        GetEnvironmentVariableW(L"CI", NULL, 0) != 0, e2e_sanitized());
}

#endif
