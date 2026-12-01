#ifndef WF_UPDATE_CHECKPOINT_H
#define WF_UPDATE_CHECKPOINT_H

#ifdef WF_UPDATE_TEST_CHECKPOINTS
void wf_update_checkpoint(const wchar_t *name);
void wf_update_checkpoint_process(const wchar_t *name, HANDLE process);
#else
#	define wf_update_checkpoint(name) ((void)0)
#	define wf_update_checkpoint_process(name, process) ((void)0)
#endif

#endif
